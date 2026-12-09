#include "mtproto/vless/vless_transport.h"

#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QMetaObject>
#include <QtCore/QRegularExpression>

#include <condition_variable>
#include <queue>
#include <thread>
#include <unordered_map>

namespace MTP::Vless {
namespace {

class WorkerPool final {
public:
	explicit WorkerPool(size_t threadCount) {
		_threads.reserve(threadCount);
		for (size_t i = 0; i != threadCount; ++i) {
			_threads.emplace_back([this] { runLoop(); });
		}
	}

	~WorkerPool() {
		{
			std::lock_guard<std::mutex> lock(_mu);
			_stopping = true;
		}
		_cv.notify_all();
		for (auto &t : _threads) {
			if (t.joinable()) {
				t.join();
			}
		}
	}

	void post(std::function<void()> task) {
		{
			std::lock_guard<std::mutex> lock(_mu);
			if (_stopping) {
				return;
			}
			_tasks.push(std::move(task));
		}
		_cv.notify_one();
	}

private:
	void runLoop() {
		while (true) {
			std::function<void()> task;
			{
				std::unique_lock<std::mutex> lock(_mu);
				_cv.wait(lock, [this] {
					return _stopping || !_tasks.empty();
				});
				if (_stopping && _tasks.empty()) {
					return;
				}
				task = std::move(_tasks.front());
				_tasks.pop();
			}
			task();
		}
	}

	std::mutex _mu;
	std::condition_variable _cv;
	std::queue<std::function<void()>> _tasks;
	std::vector<std::thread> _threads;
	bool _stopping = false;
};

WorkerPool &Pool() {
	static WorkerPool *pool = new WorkerPool(6);
	return *pool;
}

std::mutex g_engineMu;
vless_engine_t g_engine = 0;
QString g_lastAppliedConfig;

std::mutex g_registryMu;
std::atomic<uint64_t> g_nextStreamId{ 1 };
std::unordered_map<uint64_t, std::weak_ptr<StreamControl>> g_streams;

void RegisterStream(uint64_t id, const std::shared_ptr<StreamControl> &ctrl) {
	std::lock_guard<std::mutex> lock(g_registryMu);
	g_streams[id] = ctrl;
}

std::shared_ptr<StreamControl> LookupStream(uint64_t id) {
	std::lock_guard<std::mutex> lock(g_registryMu);
	const auto it = g_streams.find(id);
	return (it == g_streams.end()) ? nullptr : it->second.lock();
}

void UnregisterStream(uint64_t id) {
	std::lock_guard<std::mutex> lock(g_registryMu);
	g_streams.erase(id);
}

template <typename Fn>
int32_t CallGrowString(Fn &&fn, QString &out) {
	int32_t cap = 65536;
	for (int attempt = 0; attempt < 4; ++attempt) {
		std::vector<char> buf(size_t(cap), '\0');
		const auto rc = fn(buf.data(), cap);
		if (rc != VLESS_ERR_BUFFER_TOO_SMALL) {
			out = QString::fromUtf8(buf.data());
			return rc;
		}
		cap *= 2;
	}
	return VLESS_ERR_BUFFER_TOO_SMALL;
}

ParsedProfile DecodeNormalizedJson(const QString &jsonText) {
	ParsedProfile p;
	const auto doc = QJsonDocument::fromJson(jsonText.toUtf8());
	if (!doc.isObject()) {
		p.error = u"Invalid normalized profile JSON"_q;
		return p;
	}
	const auto obj = doc.object();
	p.ok = true;
	p.rawJson = jsonText;
	p.name = obj.value(u"name"_q).toString();
	p.address = obj.value(u"address"_q).toString();
	p.port = quint16(obj.value(u"port"_q).toInt(443));
	p.uuid = obj.value(u"uuid"_q).toString();
	p.encryption = obj.value(u"encryption"_q).toString(u"none"_q);
	p.network = obj.value(u"network"_q).toString(u"raw"_q).toLower();
	if (p.network == u"tcp"_q || p.network.isEmpty()) {
		p.network = u"raw"_q;
	}
	p.security = obj.value(u"security"_q).toString(u"tls"_q).toLower();
	p.flow = obj.value(u"flow"_q).toString();
	p.sni = obj.value(u"sni"_q).toString();
	p.fp = obj.value(u"fp"_q).toString();
	if (obj.contains(u"alpn"_q) && obj.value(u"alpn"_q).isArray()) {
		QStringList list;
		for (const auto &item : obj.value(u"alpn"_q).toArray()) {
			const auto s = item.toString().trimmed();
			if (!s.isEmpty()) {
				list.append(s);
			}
		}
		p.alpnCsv = list.join(u","_q);
	}
	p.pcs = obj.value(u"pcs"_q).toString();
	p.vcn = obj.value(u"vcn"_q).toString();
	p.ech = obj.value(u"ech"_q).toString();
	p.pbk = obj.value(u"pbk"_q).toString();
	p.sid = obj.value(u"sid"_q).toString();
	p.spx = obj.value(u"spx"_q).toString();
	p.pqv = obj.value(u"pqv"_q).toString();
	p.host = obj.value(u"host"_q).toString();
	p.path = obj.value(u"path"_q).toString();
	p.mode = obj.value(u"mode"_q).toString();
	if (obj.contains(u"extra"_q) && !obj.value(u"extra"_q).isNull()) {
		const auto extraVal = obj.value(u"extra"_q);
		if (extraVal.isObject()) {
			p.extraJson = QString::fromUtf8(
				QJsonDocument(extraVal.toObject()).toJson(QJsonDocument::Compact));
		} else if (extraVal.isString()) {
			p.extraJson = extraVal.toString();
		}
	}
	if (obj.contains(u"fm"_q) && !obj.value(u"fm"_q).isNull()) {
		const auto fmVal = obj.value(u"fm"_q);
		if (fmVal.isObject()) {
			const auto fmObj = fmVal.toObject();
			p.fmJson = QString::fromUtf8(
				QJsonDocument(fmObj).toJson(QJsonDocument::Compact));
			if (fmObj.size() == 1 && fmObj.contains(u"tcp"_q) && fmObj.value(u"tcp"_q).isArray()) {
				const auto tcp = fmObj.value(u"tcp"_q).toArray();
				if (tcp.size() == 1 && tcp[0].isObject()) {
					const auto item = tcp[0].toObject();
					if (item.value(u"type"_q).toString().compare(u"fragment"_q, Qt::CaseInsensitive) == 0
							&& item.size() <= 2) {
						p.fragMode = u"fragment"_q;
						const auto s = item.value(u"settings"_q).toObject();
						const auto readField = [&](const QString &k) {
							const auto v = s.value(k);
							return v.isString() ? v.toString() : QString();
						};
						p.fragPackets = readField(u"packets"_q);
						p.fragLength = readField(u"length"_q);
						p.fragDelay = readField(u"delay"_q);
						p.fragMaxSplit = readField(u"maxSplit"_q);
					}
				}
			}
			if (p.fragMode == u"off"_q && !fmObj.isEmpty()) {
				p.fragMode = u"custom"_q;
			}
		} else if (fmVal.isString()) {
			p.fmJson = fmVal.toString();
			if (!p.fmJson.trimmed().isEmpty()) {
				p.fragMode = u"custom"_q;
			}
		}
	}
	if (obj.contains(u"warnings"_q) && obj.value(u"warnings"_q).isArray()) {
		for (const auto &item : obj.value(u"warnings"_q).toArray()) {
			const auto w = item.toString().trimmed();
			if (!w.isEmpty()) {
				p.warnings.append(w);
			}
		}
	}
	return p;
}

ProbeStage DecodeStage(const QJsonObject &obj) {
	ProbeStage s;
	s.ok = obj.value(u"ok"_q).toBool();
	s.durationMs = obj.value(u"durationMs"_q).toInteger();
	s.error = obj.value(u"error"_q).toString();
	return s;
}

} // namespace

StreamControl::StreamControl(
	QObject *owner,
	uint64_t streamId,
	EventReceiver receiver)
: _streamId(streamId)
, _owner(owner)
, _receiver(std::move(receiver)) {
}

StreamControl::~StreamControl() {
	UnregisterStream(_streamId);
	vless_conn_t handleToClose = 0;
	{
		std::lock_guard<std::mutex> lock(_handleMu);
		handleToClose = _connHandle;
		_connHandle = 0;
	}
	if (handleToClose != 0) {
		vless_core_close(handleToClose);
	}
}

void StreamControl::detach() {
	_closed.store(true, std::memory_order_release);
	{
		std::lock_guard<std::mutex> lock(_ownerMu);
		_owner = nullptr;
		_receiver = nullptr;
	}
	UnregisterStream(_streamId);

	vless_conn_t handleToClose = 0;
	{
		std::lock_guard<std::mutex> lock(_handleMu);
		handleToClose = _connHandle;
		_connHandle = 0;
	}
	if (handleToClose != 0) {
		Pool().post([handleToClose] {
			vless_core_close(handleToClose);
		});
	}
}

bool StreamControl::isClosed() const {
	return _closed.load(std::memory_order_acquire);
}

vless_conn_t StreamControl::handle() const {
	std::lock_guard<std::mutex> lock(_handleMu);
	return _connHandle;
}

int32_t StreamControl::readNonBlocking(uint8_t *buf, int32_t cap) {
	vless_conn_t h = 0;
	{
		std::lock_guard<std::mutex> lock(_handleMu);
		h = _connHandle;
	}
	if (h == 0 || _closed.load(std::memory_order_acquire)) {
		return VLESS_ERR_CLOSED;
	}
	return vless_core_read(h, buf, cap, 0);
}

int32_t StreamControl::writeNonBlocking(const uint8_t *data, int32_t len) {
	vless_conn_t h = 0;
	{
		std::lock_guard<std::mutex> lock(_handleMu);
		h = _connHandle;
	}
	if (h == 0 || _closed.load(std::memory_order_acquire)) {
		return VLESS_ERR_CLOSED;
	}
	return vless_core_write(h, data, len, 0);
}

QString StreamControl::lastError() const {
	std::lock_guard<std::mutex> lock(_handleMu);
	return _lastError;
}

void StreamControl::finishDial(vless_conn_t handle, const QString &errText) {
	if (_closed.load(std::memory_order_acquire)) {
		if (handle != 0) {
			vless_core_close(handle);
		}
		UnregisterStream(_streamId);
		return;
	}

	if (handle == 0) {
		{
			std::lock_guard<std::mutex> lock(_handleMu);
			_lastError = errText;
		}
		enqueueEvents(VLESS_EVENT_ERROR);
		return;
	}

	{
		std::unique_lock<std::mutex> lock(_handleMu);
		if (_closed.load(std::memory_order_acquire)) {
			_connHandle = 0;
			lock.unlock();
			vless_core_close(handle);
			UnregisterStream(_streamId);
			return;
		}
		_connHandle = handle;
	}

	const auto rc = vless_core_set_event_callback(
		handle,
		&Transport::OnCoreEvent,
		uintptr_t(_streamId));
	if (rc != VLESS_OK) {
		enqueueEvents(VLESS_EVENT_ERROR);
	}
}

void StreamControl::enqueueEvents(uint32_t events) {
	if (events == 0 || _closed.load(std::memory_order_acquire)) {
		return;
	}
	_pendingEvents.fetch_or(events, std::memory_order_acq_rel);
	if (!_notifyQueued.exchange(true, std::memory_order_acq_rel)) {
		std::lock_guard<std::mutex> lock(_ownerMu);
		if (_closed.load(std::memory_order_acquire) || _owner == nullptr) {
			return;
		}
		const auto self = shared_from_this();
		QMetaObject::invokeMethod(_owner, [self] {
			self->drainOnOwnerThread();
		}, Qt::QueuedConnection);
	}
}

void StreamControl::drainOnOwnerThread() {
	_notifyQueued.store(false, std::memory_order_release);
	const auto events = _pendingEvents.exchange(0, std::memory_order_acq_rel);
	if (_closed.load(std::memory_order_acquire) || events == 0) {
		return;
	}
	EventReceiver cb;
	{
		std::lock_guard<std::mutex> lock(_ownerMu);
		if (_closed.load(std::memory_order_acquire) || !_receiver) {
			return;
		}
		cb = _receiver;
	}
	cb(events);
}

vless_engine_t Transport::EnsureEngine() {
	std::lock_guard<std::mutex> lock(g_engineMu);
	if (g_engine != 0) {
		return g_engine;
	}
	if (vless_core_init() != VLESS_OK) {
		return 0;
	}
	g_engine = vless_core_create();
	return g_engine;
}

bool Transport::ApplyConfig(const QString &configJson, QString *outError) {
	if (configJson.isEmpty()) {
		std::lock_guard<std::mutex> lock(g_engineMu);
		g_lastAppliedConfig.clear();
		return true;
	}
	const auto engine = EnsureEngine();
	if (engine == 0) {
		if (outError) {
			*outError = GetLastError(0);
		}
		return false;
	}
	std::lock_guard<std::mutex> lock(g_engineMu);
	if (g_lastAppliedConfig == configJson) {
		return true;
	}
	const auto utf8 = configJson.toUtf8();
	const auto rc = vless_core_apply_config(engine, utf8.constData());
	if (rc == VLESS_OK) {
		g_lastAppliedConfig = configJson;
		return true;
	}
	if (outError) {
		*outError = GetLastError(engine);
	}
	return false;
}

bool Transport::SetDnsServers(const QString &csvServers) {
	EnsureEngine();
	const auto utf8 = csvServers.toUtf8();
	return vless_core_set_dns_servers(utf8.constData()) == VLESS_OK;
}

ValidationResult Transport::ValidateConfig(const QString &input) {
	EnsureEngine();
	ValidationResult res;
	const auto utf8 = input.toUtf8();
	std::vector<char> errBuf(4096, '\0');
	const auto rc = CallGrowString([&](char *buf, int32_t cap) {
		return vless_core_validate_config(
			utf8.constData(),
			buf,
			cap,
			errBuf.data(),
			int32_t(errBuf.size()));
	}, res.normalizedJson);
	res.error = QString::fromUtf8(errBuf.data());
	res.ok = (rc == VLESS_OK) && !res.normalizedJson.isEmpty() && res.error.isEmpty();
	if (res.ok) {
		const auto decoded = DecodeNormalizedJson(res.normalizedJson);
		res.warnings = decoded.warnings;
	}
	return res;
}

ParsedProfile Transport::ParseInput(const QString &input) {
	EnsureEngine();
	const auto trimmed = input.trimmed();
	const auto utf8 = trimmed.toUtf8();
	QString outJson;
	std::vector<char> errBuf(4096, '\0');
	const auto rc = CallGrowString([&](char *buf, int32_t cap) {
		return vless_core_validate_config(
			utf8.constData(),
			buf,
			cap,
			errBuf.data(),
			int32_t(errBuf.size()));
	}, outJson);
	const auto errText = QString::fromUtf8(errBuf.data());
	if (rc != VLESS_OK || outJson.isEmpty()) {
		ParsedProfile fail;
		fail.ok = false;
		fail.error = errText.isEmpty() ? u"Invalid VLESS configuration"_q : errText;
		return fail;
	}
	return DecodeNormalizedJson(outJson);
}

QString Transport::BuildLink(const QString &profileJson, QString *outError) {
	EnsureEngine();
	const auto utf8 = profileJson.toUtf8();
	QString outLink;
	std::vector<char> errBuf(4096, '\0');
	const auto rc = CallGrowString([&](char *buf, int32_t cap) {
		return vless_core_build_link(
			utf8.constData(),
			buf,
			cap,
			errBuf.data(),
			int32_t(errBuf.size()));
	}, outLink);
	if (outError) {
		*outError = QString::fromUtf8(errBuf.data());
	}
	return (rc == VLESS_OK) ? outLink : QString();
}

std::vector<ParsedProfile> Transport::ParseBatch(const QString &rawText) {
	std::vector<ParsedProfile> results;
	const auto trimmed = rawText.trimmed();
	if (trimmed.isEmpty()) {
		return results;
	}
	QStringList candidates;
	if (trimmed.startsWith('[')) {
		const auto doc = QJsonDocument::fromJson(trimmed.toUtf8());
		if (doc.isArray()) {
			for (const auto &v : doc.array()) {
				if (v.isString()) {
					candidates.append(v.toString());
				} else if (v.isObject()) {
					candidates.append(QString::fromUtf8(
						QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact)));
				}
			}
		} else {
			candidates.append(trimmed);
		}
	} else if (trimmed.startsWith('{')) {
		const auto doc = QJsonDocument::fromJson(trimmed.toUtf8());
		if (doc.isObject() && doc.object().value(u"outbounds"_q).isArray()) {
			const auto arr = doc.object().value(u"outbounds"_q).toArray();
			bool split = false;
			for (const auto &item : arr) {
				const auto ob = item.toObject();
				if (ob.value(u"protocol"_q).toString().compare(u"vless"_q, Qt::CaseInsensitive) == 0) {
					QJsonObject wrap;
					wrap.insert(u"outbounds"_q, QJsonArray{ ob });
					candidates.append(QString::fromUtf8(
						QJsonDocument(wrap).toJson(QJsonDocument::Compact)));
					split = true;
				}
			}
			if (!split) {
				candidates.append(trimmed);
			}
		} else {
			candidates.append(trimmed);
		}
	} else {
		const auto lines = trimmed.split(QRegularExpression(u"[\\r\\n]+"_q), Qt::SkipEmptyParts);
		for (const auto &line : lines) {
			const auto t = line.trimmed();
			if (!t.isEmpty()) {
				candidates.append(t);
			}
		}
	}
	results.reserve(candidates.size());
	for (const auto &c : candidates) {
		results.push_back(ParseInput(c));
	}
	return results;
}

ProbeReport Transport::ProbeConfig(
		const QString &configInput,
		const QString &targetHost,
		quint16 targetPort,
		quint32 timeoutMs) {
	ProbeReport report;
	const auto engine = EnsureEngine();
	if (engine == 0) {
		report.error = u"vless-core engine unavailable"_q;
		return report;
	}
	const auto cfgUtf8 = configInput.toUtf8();
	const auto hostUtf8 = targetHost.toUtf8();
	QString jsonText;
	CallGrowString([&](char *buf, int32_t cap) {
		return vless_core_probe(
			engine,
			cfgUtf8.constData(),
			hostUtf8.isEmpty() ? nullptr : hostUtf8.constData(),
			targetPort,
			timeoutMs,
			buf,
			cap);
	}, jsonText);
	const auto doc = QJsonDocument::fromJson(jsonText.toUtf8());
	if (!doc.isObject()) {
		report.error = jsonText.isEmpty() ? GetLastError(engine) : jsonText;
		return report;
	}
	const auto obj = doc.object();
	report.ok = obj.value(u"ok"_q).toBool();
	report.totalDurationMs = obj.value(u"totalDurationMs"_q).toInteger();
	report.error = obj.value(u"error"_q).toString();
	report.tcp = DecodeStage(obj.value(u"tcp"_q).toObject());
	report.xrayHandshake = DecodeStage(obj.value(u"xrayHandshake"_q).toObject());
	report.mtprotoProbe = DecodeStage(obj.value(u"mtprotoProbe"_q).toObject());
	return report;
}

QString Transport::GetStatsJson() {
	const auto engine = EnsureEngine();
	if (engine == 0) {
		return u"{}"_q;
	}
	QString out;
	if (CallGrowString([&](char *buf, int32_t cap) {
		return vless_core_get_stats(engine, buf, cap);
	}, out) != VLESS_OK) {
		return u"{}"_q;
	}
	return out;
}

QString Transport::GetLogs() {
	QString out;
	CallGrowString([&](char *buf, int32_t cap) {
		return vless_core_get_logs(buf, cap);
	}, out);
	return out;
}

QString Transport::GetLastError(uint64_t handle) {
	std::vector<char> buf(4096, '\0');
	if (vless_core_get_last_error(handle, buf.data(), int32_t(buf.size())) == VLESS_OK) {
		return QString::fromUtf8(buf.data());
	}
	return QString();
}

QString Transport::GetVersion() {
	const char *v = vless_core_get_version();
	return v ? QString::fromUtf8(v) : QString();
}

QString Transport::SummaryBadge(const ParsedProfile &p) {
	auto net = (p.network.compare(u"xhttp"_q, Qt::CaseInsensitive) == 0)
		? u"XHTTP"_q
		: u"TCP"_q;
	if (p.network.compare(u"xhttp"_q, Qt::CaseInsensitive) == 0 && !p.mode.isEmpty()) {
		net += '(' + p.mode + ')';
	}
	const auto sec = (p.security.compare(u"reality"_q, Qt::CaseInsensitive) == 0)
		? u"REALITY"_q
		: u"TLS"_q;
	auto badge = net + u" · "_q + sec;
	if (!p.flow.isEmpty()) {
		badge += u" · "_q + p.flow;
	}
	if (p.fragMode != u"off"_q) {
		badge += u" · frag"_q;
	}
	return badge;
}

QString Transport::MaskedUuid(const QString &uuid) {
	if (uuid.isEmpty()) {
		return QString();
	}
	if (uuid.size() <= 10) {
		return u"***"_q;
	}
	return uuid.left(4) + u"…"_q + uuid.right(4);
}

std::shared_ptr<StreamControl> Transport::ConnectAsync(
		QObject *owner,
		const QString &targetHost,
		quint16 targetPort,
		const QString &configJson,
		quint32 timeoutMs,
		StreamControl::EventReceiver receiver) {
	if (!owner || targetHost.isEmpty() || targetPort == 0 || configJson.isEmpty()) {
		return nullptr;
	}
	const auto id = g_nextStreamId.fetch_add(1, std::memory_order_relaxed);
	std::shared_ptr<StreamControl> ctrl(
		new StreamControl(owner, id, std::move(receiver)));
	RegisterStream(id, ctrl);

	const auto hostUtf8 = targetHost.toUtf8();
	const auto cfgUtf8 = configJson.toUtf8();

	Pool().post([ctrl, hostUtf8, targetPort, cfgUtf8, timeoutMs] {
		if (ctrl->isClosed()) {
			UnregisterStream(ctrl->_streamId);
			return;
		}
		const auto engine = EnsureEngine();
		if (engine == 0) {
			ctrl->finishDial(0, u"vless-core engine unavailable"_q);
			return;
		}
		const auto handle = vless_core_connect(
			engine,
			hostUtf8.constData(),
			uint16_t(targetPort),
			cfgUtf8.constData(),
			timeoutMs == 0 ? 12000U : uint32_t(timeoutMs));
		const auto err = (handle == 0) ? GetLastError(engine) : QString();
		ctrl->finishDial(handle, err);
	});

	return ctrl;
}

void Transport::OnCoreEvent(vless_conn_t, uint32_t events, uintptr_t userData) {
	const auto ctrl = LookupStream(uint64_t(userData));
	if (ctrl) {
		ctrl->enqueueEvents(events);
	}
}

} // namespace MTP::Vless
