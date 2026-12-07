#pragma once

#include "mtproto/details/mtproto_abstract_socket.h"
#include "mtproto/mtproto_proxy_data.h"
#include "mtproto/vless/vless_transport.h"

#include <QtCore/QByteArray>
#include <memory>

namespace MTP::details {

class VlessSocket final : public AbstractSocket {
public:
	VlessSocket(
		not_null<QThread*> thread,
		const ProxyData &proxy);
	~VlessSocket() override;

	void connectToHost(const QString &address, int port) override;
	bool isGoodStartNonce(bytes::const_span nonce) override;
	void timedOut() override;
	bool isConnected() override;
	bool hasBytesAvailable() override;
	int64 read(bytes::span buffer) override;
	void write(bytes::const_span prefix, bytes::const_span buffer) override;

	int32 debugState() override;
	QString debugPostfix() const override;

private:
	enum class State {
		NotConnected,
		Connecting,
		Connected,
		Disconnected,
		Error,
	};

	void handleCoreEvents(uint32_t events);
	bool flushOutgoing();
	void failSocket(const QString &reason);

	const ProxyData _proxy;
	std::shared_ptr<Vless::StreamControl> _control;
	QByteArray _incoming;
	int _incomingOffset = 0;
	QByteArray _outgoing;
	int _outgoingOffset = 0;
	State _state = State::NotConnected;

};

} // namespace MTP::details
