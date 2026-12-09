#pragma once

#include "mtproto/vless/vless_core.h"

#include <QtCore/QPointer>
#include <QtCore/QString>
#include <QtCore/QStringList>

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

namespace MTP::Vless {

struct ValidationResult {
	bool ok = false;
	QString normalizedJson;
	QString error;
	QStringList warnings;
};

struct ParsedProfile {
	bool ok = false;
	QString name;
	QString address;
	quint16 port = 443;
	QString uuid;
	QString encryption = u"none"_q;
	QString network = u"raw"_q;
	QString security = u"tls"_q;
	QString flow;
	QString sni;
	QString fp;
	QString alpnCsv;
	QString pcs;
	QString vcn;
	QString ech;
	QString pbk;
	QString sid;
	QString spx;
	QString pqv;
	QString host;
	QString path;
	QString mode;
	QString extraJson;
	QString fmJson;
	QString fragMode = u"off"_q;
	QString fragPackets;
	QString fragLength;
	QString fragDelay;
	QString fragMaxSplit;
	QString rawJson;
	QStringList warnings;
	QString error;
};

struct ProbeStage {
	bool ok = false;
	qint64 durationMs = 0;
	QString error;
};

struct ProbeReport {
	bool ok = false;
	ProbeStage tcp;
	ProbeStage xrayHandshake;
	ProbeStage mtprotoProbe;
	qint64 totalDurationMs = 0;
	QString error;
};

class StreamControl final : public std::enable_shared_from_this<StreamControl> {
public:
	using EventReceiver = std::function<void(uint32_t events)>;

	~StreamControl();

	void detach();
	[[nodiscard]] bool isClosed() const;
	[[nodiscard]] vless_conn_t handle() const;
	int32_t readNonBlocking(uint8_t *buf, int32_t cap);
	int32_t writeNonBlocking(const uint8_t *data, int32_t len);
	[[nodiscard]] QString lastError() const;

private:
	StreamControl(QObject *owner, uint64_t streamId, EventReceiver receiver);

	void finishDial(vless_conn_t handle, const QString &errText);
	void enqueueEvents(uint32_t events);
	void drainOnOwnerThread();

	const uint64_t _streamId;
	mutable std::mutex _ownerMu;
	QObject *_owner = nullptr;
	EventReceiver _receiver;

	mutable std::mutex _handleMu;
	vless_conn_t _connHandle = 0;
	QString _lastError;

	std::atomic<bool> _closed{ false };
	std::atomic<uint32_t> _pendingEvents{ 0 };
	std::atomic<bool> _notifyQueued{ false };

	friend class Transport;
};

class Transport final {
public:
	static vless_engine_t EnsureEngine();
	static bool ApplyConfig(const QString &configJson, QString *outError = nullptr);
	static bool SetDnsServers(const QString &csvServers);

	[[nodiscard]] static ValidationResult ValidateConfig(const QString &input);
	[[nodiscard]] static ParsedProfile ParseInput(const QString &input);
	[[nodiscard]] static QString BuildLink(
		const QString &profileJson,
		QString *outError = nullptr);
	[[nodiscard]] static std::vector<ParsedProfile> ParseBatch(
		const QString &rawText);
	[[nodiscard]] static ProbeReport ProbeConfig(
		const QString &configInput,
		const QString &targetHost = u"149.154.167.50"_q,
		quint16 targetPort = 443,
		quint32 timeoutMs = 8000);

	[[nodiscard]] static QString GetStatsJson();
	[[nodiscard]] static QString GetLogs();
	[[nodiscard]] static QString GetLastError(uint64_t handle = 0);
	[[nodiscard]] static QString GetVersion();

	[[nodiscard]] static QString SummaryBadge(const ParsedProfile &profile);
	[[nodiscard]] static QString MaskedUuid(const QString &uuid);

	[[nodiscard]] static std::shared_ptr<StreamControl> ConnectAsync(
		QObject *owner,
		const QString &targetHost,
		quint16 targetPort,
		const QString &configJson,
		quint32 timeoutMs,
		StreamControl::EventReceiver receiver);

private:
	static void OnCoreEvent(vless_conn_t conn, uint32_t events, uintptr_t userData);
	friend class StreamControl;
};

} // namespace MTP::Vless
