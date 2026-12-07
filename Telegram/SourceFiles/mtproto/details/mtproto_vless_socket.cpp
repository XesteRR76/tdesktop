#include "mtproto/details/mtproto_vless_socket.h"

#include <QtCore/QMetaObject>
#include <QtCore/QPointer>
#include <QtCore/QtEndian>
#include <QtNetwork/QAbstractSocket>

namespace MTP::details {

VlessSocket::VlessSocket(
	not_null<QThread*> thread,
	const ProxyData &proxy)
: AbstractSocket(thread)
, _proxy(proxy) {
	Expects(proxy.type == ProxyData::Type::Vless);
}

VlessSocket::~VlessSocket() {
	if (_control) {
		_control->detach();
		_control.reset();
	}
}

void VlessSocket::connectToHost(const QString &address, int port) {
	Expects(_state == State::NotConnected);

	if (_proxy.password.trimmed().isEmpty() || address.isEmpty() || port <= 0) {
		_state = State::Connecting;
		const auto weak = QPointer<VlessSocket>(this);
		QMetaObject::invokeMethod(this, [this, weak] {
			if (weak) {
				failSocket(u"Invalid VLESS configuration or target"_q);
			}
		}, Qt::QueuedConnection);
		return;
	}

	_state = State::Connecting;
	_control = Vless::Transport::ConnectAsync(
		this,
		address,
		quint16(port),
		_proxy.password,
		12000,
		[this](uint32_t events) {
			handleCoreEvents(events);
		});
	if (!_control) {
		const auto weak = QPointer<VlessSocket>(this);
		QMetaObject::invokeMethod(this, [this, weak] {
			if (weak) {
				failSocket(u"Failed to start VLESS dial"_q);
			}
		}, Qt::QueuedConnection);
	}
}

bool VlessSocket::isGoodStartNonce(bytes::const_span nonce) {
	Expects(nonce.size() >= 2 * sizeof(uint32));

	const auto bytes = nonce.data();
	const auto zero = gsl::to_integer<uchar>(nonce.front());
	const auto first = qFromUnaligned<uint32>(bytes);
	const auto second = qFromUnaligned<uint32>(bytes + sizeof(uint32));
	return (zero != 0xEFU)
		&& (first != 0x44414548U)
		&& (first != 0x54534F50U)
		&& (first != 0x20544547U)
		&& (first != 0xEEEEEEEEU)
		&& (first != 0xDDDDDDDDU)
		&& (first != 0x02010316U)
		&& (second != 0x00000000U);
}

void VlessSocket::timedOut() {
	if (_control) {
		_control->detach();
		_control.reset();
	}
	if (_state != State::Disconnected && _state != State::Error) {
		logError(QAbstractSocket::SocketTimeoutError, u"VLESS socket timeout"_q);
		_state = State::Error;
	}
}

bool VlessSocket::isConnected() {
	return (_state == State::Connected);
}

bool VlessSocket::hasBytesAvailable() {
	return (_incomingOffset < _incoming.size());
}

int64 VlessSocket::read(bytes::span buffer) {
	const auto available = _incoming.size() - _incomingOffset;
	if (available <= 0) {
		return 0;
	}
	const auto count = int(std::min<std::size_t>(available, buffer.size()));
	if (!count) {
		return 0;
	}
	bytes::copy(
		buffer,
		bytes::make_span(_incoming).subspan(_incomingOffset, count));
	_incomingOffset += count;
	if (_incomingOffset == _incoming.size()) {
		_incoming.clear();
		_incomingOffset = 0;
	} else if (_incomingOffset >= 64 * 1024
		&& _incomingOffset >= _incoming.size() / 2) {
		_incoming.remove(0, _incomingOffset);
		_incomingOffset = 0;
	}
	return count;
}

void VlessSocket::write(
		bytes::const_span prefix,
		bytes::const_span buffer) {
	Expects(!buffer.empty());

	if (!isConnected() || !_control) {
		return;
	}
	if (!prefix.empty()) {
		_outgoing.append(
			reinterpret_cast<const char*>(prefix.data()),
			int(prefix.size()));
	}
	_outgoing.append(
		reinterpret_cast<const char*>(buffer.data()),
		int(buffer.size()));
	flushOutgoing();
}

int32 VlessSocket::debugState() {
	return int32(_state);
}

QString VlessSocket::debugPostfix() const {
	return u"_vless"_q;
}

bool VlessSocket::flushOutgoing() {
	if (!_control || !isConnected()) {
		return true;
	}
	while (_outgoingOffset < _outgoing.size()) {
		const auto remaining = _outgoing.size() - _outgoingOffset;
		const auto written = _control->writeNonBlocking(
			reinterpret_cast<const uint8_t*>(_outgoing.constData() + _outgoingOffset),
			int32_t(remaining));
		if (written == VLESS_ERR_WOULD_BLOCK) {
			break;
		}
		if (written < 0) {
			failSocket(Vless::Transport::GetLastError(_control->handle()));
			return false;
		}
		if (written == 0) {
			break;
		}
		_outgoingOffset += written;
	}
	if (_outgoingOffset == _outgoing.size()) {
		_outgoing.clear();
		_outgoingOffset = 0;
	} else if (_outgoingOffset >= 64 * 1024
		&& _outgoingOffset >= _outgoing.size() / 2) {
		_outgoing.remove(0, _outgoingOffset);
		_outgoingOffset = 0;
	}
	return true;
}

void VlessSocket::failSocket(const QString &reason) {
	if (_control) {
		_control->detach();
		_control.reset();
	}
	if (_state == State::Disconnected || _state == State::Error) {
		return;
	}
	logError(QAbstractSocket::UnknownSocketError, reason.isEmpty() ? u"VLESS error"_q : reason);
	_state = State::Error;
	_error.fire({});
}

void VlessSocket::handleCoreEvents(uint32_t events) {
	if (_state == State::Disconnected || _state == State::Error || !_control) {
		return;
	}
	const auto weak = QPointer<VlessSocket>(this);

	if ((events & VLESS_EVENT_CONNECTED) && (_state == State::Connecting)) {
		_state = State::Connected;
		_connected.fire({});
		if (!weak || _state != State::Connected || !_control) {
			return;
		}
	}

	bool hitEof = false;
	if (events & VLESS_EVENT_READABLE) {
		bool gotBytes = false;
		uint8_t chunk[65536];
		while (weak && _state == State::Connected && _control) {
			const auto n = _control->readNonBlocking(chunk, int32_t(sizeof(chunk)));
			if (n == VLESS_ERR_WOULD_BLOCK) {
				break;
			}
			if (n == VLESS_ERR_EOF) {
				hitEof = true;
				break;
			}
			if (n < 0) {
				failSocket(_control->lastError());
				return;
			}
			if (n > 0) {
				_incoming.append(reinterpret_cast<const char*>(chunk), int(n));
				gotBytes = true;
			} else {
				break;
			}
		}
		if (gotBytes && weak && _state == State::Connected) {
			_readyRead.fire({});
		}
		if (!weak || !_control) {
			return;
		}
	}

	if ((events & (VLESS_EVENT_WRITABLE | VLESS_EVENT_CONNECTED)) && isConnected()) {
		if (!flushOutgoing() || !weak || !_control) {
			return;
		}
	}

	if (hitEof || (events & VLESS_EVENT_EOF)) {
		if (_control) {
			_control->detach();
			_control.reset();
		}
		_state = State::Disconnected;
		_disconnected.fire({});
		return;
	}

	if (events & VLESS_EVENT_ERROR) {
		const auto err = _control ? _control->lastError() : QString();
		failSocket(err);
	}
}

} // namespace MTP::details
