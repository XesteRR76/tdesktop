#include "boxes/vless_proxy_box.h"

#include "base/timer.h"
#include "boxes/abstract_box.h"
#include "core/application.h"
#include "core/core_settings_proxy.h"
#include "lang/lang_instance.h"
#include "lang/lang_keys.h"
#include "ui/boxes/confirm_box.h"
#include "ui/layers/generic_box.h"
#include "ui/text/text_utilities.h"
#include "ui/toast/toast.h"
#include "ui/widgets/buttons.h"
#include "ui/widgets/checkbox.h"
#include "ui/widgets/fields/input_field.h"
#include "ui/widgets/fields/password_input.h"
#include "ui/widgets/labels.h"
#include "ui/wrap/slide_wrap.h"
#include "ui/wrap/vertical_layout.h"

#include "styles/style_boxes.h"
#include "styles/style_connection_box.h"
#include "styles/style_info.h"
#include "styles/style_layers.h"
#include "styles/style_settings.h"
#include "styles/style_widgets.h"

#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QLocale>
#include <QtCore/QPointer>
#include <QtGui/QClipboard>
#include <QtGui/QGuiApplication>

#include <crl/crl.h>

namespace VlessUi {
namespace {

QString FormatProbeReportText(const MTP::Vless::ProbeReport &r) {
	const auto fmtStage = [](const QString &name, const MTP::Vless::ProbeStage &s) {
		auto line = name + u": "_q
			+ (s.ok ? Tr("OK", "ОК") : Tr("FAIL", "ОШИБКА"))
			+ u" ("_q + QString::number(s.durationMs) + u" ms)"_q;
		if (!s.error.isEmpty()) {
			line += u" — "_q + s.error;
		}
		return line;
	};
	QStringList lines{
		fmtStage(Tr("1. TCP Connect", "1. TCP подключение"), r.tcp),
		fmtStage(Tr("2. Xray Handshake", "2. Handshake Xray"), r.xrayHandshake),
		fmtStage(Tr("3. MTProto Probe", "3. Проверка MTProto"), r.mtprotoProbe),
		QString(),
		Tr("Total", "Всего") + u": "_q + QString::number(r.totalDurationMs) + u" ms"_q,
	};
	if (!r.error.isEmpty()) {
		lines.append(Tr("Error", "Ошибка") + u": "_q + r.error);
	}
	return lines.join('\n');
}

void AddFieldLabel(not_null<Ui::VerticalLayout*> parent, const QString &text) {
	parent->add(
		object_ptr<Ui::FlatLabel>(parent, text, st::proxyEditTitle),
		st::proxyEditTitlePadding);
}

QPointer<Ui::InputField> AddSingleInput(
		not_null<Ui::VerticalLayout*> parent,
		const QString &label,
		const QString &placeholder) {
	AddFieldLabel(parent, label);
	auto w = object_ptr<Ui::InputField>(
		parent,
		st::connectionUserInputField,
		rpl::single(placeholder),
		QString());
	const auto ptr = QPointer<Ui::InputField>(w.data());
	parent->add(std::move(w), st::proxyEditInputPadding);
	return ptr;
}

QPointer<Ui::PasswordInput> AddPasswordInput(
		not_null<Ui::VerticalLayout*> parent,
		const QString &label,
		const QString &placeholder) {
	AddFieldLabel(parent, label);
	auto wrap = object_ptr<Ui::RpWidget>(parent);
	auto pass = Ui::CreateChild<Ui::PasswordInput>(
		wrap.data(),
		st::connectionPasswordInputField,
		rpl::single(placeholder),
		QString());
	pass->move(0, 0);
	pass->heightValue(
	) | rpl::on_next([=, rawWrap = wrap.data()](int height) {
		rawWrap->resize(rawWrap->width(), height);
	}, pass->lifetime());
	wrap->widthValue(
	) | rpl::on_next([=](int width) {
		pass->resize(width, pass->height());
	}, pass->lifetime());
	parent->add(std::move(wrap), st::proxyEditInputPadding);
	return QPointer<Ui::PasswordInput>(pass);
}

} // namespace

bool IsRussianUi() {
	const auto id = Lang::GetInstance().id();
	if (id.startsWith(u"ru"_q, Qt::CaseInsensitive)) {
		return true;
	}
	if (id.isEmpty()) {
		return QLocale::system().language() == QLocale::Russian;
	}
	return false;
}

QString Tr(const char *en, const char *ru) {
	return IsRussianUi()
		? QString::fromUtf8(ru)
		: QString::fromUtf8(en);
}

void ShowProbeBox(
		std::shared_ptr<Ui::Show> show,
		const QString &configJson) {
	if (!show || configJson.trimmed().isEmpty()) {
		return;
	}
	show->showBox(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(Tr("3-Stage Connection Test", "3-этапная проверка соединения")));
		box->addButton(tr::lng_close(), [=] { box->closeBox(); });

		const auto label = box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			Tr(
				"Running TCP, Xray handshake, and MTProto probe...",
				"Выполняется проверка TCP, Xray handshake и MTProto..."),
			st::boxLabel));
		label->setSelectable(true);

		const auto weak = base::make_weak(box);
		const auto weakLabel = QPointer<Ui::FlatLabel>(label);
		crl::async([=] {
			const auto report = MTP::Vless::Transport::ProbeConfig(configJson);
			const auto formatted = FormatProbeReportText(report);
			crl::on_main([=] {
				if (weak && weakLabel) {
					weakLabel->setText(formatted);
				}
			});
		});
	}));
}

void ShowBatchImportBox(
		std::shared_ptr<Ui::Show> show,
		Fn<void(const MTP::ProxyData &)> addProxy) {
	if (!show) {
		return;
	}
	show->showBox(Box([=](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(Tr("Import VLESS / Xray JSON", "Импорт VLESS / Xray JSON")));

		box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			Tr(
				"Paste one or more vless:// links (one per line), a JSON array, or an Xray JSON outbound configuration.",
				"Вставьте одну или несколько ссылок vless:// (по строкам), JSON-массив или конфигурацию outbound Xray."),
			st::boxDividerLabel));

		const auto input = box->addRow(object_ptr<Ui::InputField>(
			box,
			st::defaultInputField,
			Ui::InputField::Mode::MultiLine,
			rpl::single(u"vless://..."_q),
			QString()));
		const auto clip = QGuiApplication::clipboard()->text().trimmed();
		if (clip.contains(u"vless://"_q, Qt::CaseInsensitive) || clip.startsWith('{') || clip.startsWith('[')) {
			input->setText(clip);
		}
		input->setFocus();

		box->addButton(rpl::single(Tr("Import", "Импорт")), [=] {
			const auto raw = input->getLastText();
			const auto parsedList = MTP::Vless::Transport::ParseBatch(raw);
			int okCount = 0;
			int failCount = 0;
			QString firstError;
			for (const auto &p : parsedList) {
				if (!p.ok) {
					++failCount;
					if (firstError.isEmpty()) {
						firstError = p.error;
					}
					continue;
				}
				MTP::ProxyData proxy;
				proxy.type = MTP::ProxyData::Type::Vless;
				proxy.host = p.address;
				proxy.port = p.port;
				proxy.user = p.name.isEmpty()
					? MTP::Vless::Transport::SummaryBadge(p)
					: (p.name + u" ("_q + MTP::Vless::Transport::SummaryBadge(p) + ')');
				proxy.password = p.rawJson;
				addProxy(proxy);
				++okCount;
			}
			auto summary = Tr("Imported %1 VLESS profile(s)", "Импортировано профилей VLESS: %1")
				.arg(okCount);
			if (failCount > 0) {
				summary += Tr(" (%1 failed)", " (ошибок: %1)").arg(failCount);
				if (!firstError.isEmpty()) {
					summary += u": "_q + firstError;
				}
			}
			show->showToast(summary);
			if (okCount > 0) {
				box->closeBox();
			}
		});
		box->addButton(tr::lng_cancel(), [=] { box->closeBox(); });
	}));
}

void ShowDiagnosticsBox(
		std::shared_ptr<Ui::Show> show,
		const Core::SettingsProxy &settings) {
	if (!show) {
		return;
	}
	show->showBox(Box([=, strict = settings.vlessStrictMode()](not_null<Ui::GenericBox*> box) {
		box->setTitle(rpl::single(Tr("VLESS Stats & Diagnostics", "Статистика и диагностика VLESS")));

		const auto buildReport = [strict] {
			const auto ver = MTP::Vless::Transport::GetVersion();
			const auto stats = MTP::Vless::Transport::GetStatsJson();
			const auto logs = MTP::Vless::Transport::GetLogs();
			QStringList lines;
			lines.append(u"Core: "_q + (ver.isEmpty() ? u"uninitialized"_q : ver));
			lines.append(Tr("Strict mode (no fallback): ", "Строгий режим (без fallback): ")
				+ (strict ? Tr("ON", "ВКЛ") : Tr("OFF", "ВЫКЛ")));
			const auto doc = QJsonDocument::fromJson(stats.toUtf8());
			if (doc.isObject()) {
				const auto stObj = doc.object();
				lines.append(QString(u"Active conns: %1 | Dials: %2 (failed: %3) | RX: %4 B | TX: %5 B"_q)
					.arg(stObj.value(u"activeConns"_q).toInteger())
					.arg(stObj.value(u"totalDials"_q).toInteger())
					.arg(stObj.value(u"failedDials"_q).toInteger())
					.arg(stObj.value(u"rxBytes"_q).toInteger())
					.arg(stObj.value(u"txBytes"_q).toInteger()));
			}
			lines.append(QString());
			lines.append(Tr(
				"Scope: MTProto traffic flows through embedded Xray-core. Voice/video calls (WebRTC) and WebView/Mini Apps do not tunnel natively through VLESS (no local SOCKS5/VPN proxy is used).",
				"Область действия: трафик MTProto идёт через встроенный Xray-core. Голосовые/видеозвонки (WebRTC) и WebView/Mini Apps не туннелируются через VLESS (локальный SOCKS5/VPN не создаётся)."));
			lines.append(QString());
			lines.append(u"--- Redacted Diagnostic Log ---"_q);
			lines.append(logs.isEmpty() ? u"(empty)"_q : logs);
			return lines.join('\n');
		};

		const auto reportText = buildReport();
		const auto label = box->addRow(object_ptr<Ui::FlatLabel>(
			box,
			reportText,
			st::boxLabel));
		label->setSelectable(true);

		box->addLeftButton(rpl::single(Tr("Copy Log", "Копировать")), [=] {
			QGuiApplication::clipboard()->setText(reportText);
			show->showToast(Tr("Copied to clipboard", "Скопировано в буфер обмена"));
		});
		box->addButton(tr::lng_close(), [=] { box->closeBox(); });
	}));
}

struct EditorPanel::Impl {
	std::shared_ptr<Ui::Show> show;
	Fn<void(const MTP::Vless::ParsedProfile &)> onImported;
	QString backingJson;

	QPointer<Ui::InputField> name;
	QPointer<Ui::PasswordInput> uuid;
	QPointer<Ui::InputField> encryption;

	std::shared_ptr<Ui::RadioenumGroup<int>> transportGroup;
	std::shared_ptr<Ui::RadioenumGroup<int>> securityGroup;
	std::shared_ptr<Ui::RadioenumGroup<int>> flowGroup;
	std::shared_ptr<Ui::RadioenumGroup<int>> modeGroup;
	std::shared_ptr<Ui::RadioenumGroup<int>> fpGroup;
	std::shared_ptr<Ui::RadioenumGroup<int>> fragGroup;

	QPointer<Ui::SlideWrap<Ui::VerticalLayout>> tcpWrap;
	QPointer<Ui::SlideWrap<Ui::VerticalLayout>> xhttpWrap;
	QPointer<Ui::SlideWrap<Ui::VerticalLayout>> tlsWrap;
	QPointer<Ui::SlideWrap<Ui::VerticalLayout>> realityWrap;
	QPointer<Ui::SlideWrap<Ui::VerticalLayout>> fragFieldsWrap;
	QPointer<Ui::SlideWrap<Ui::VerticalLayout>> fmRawWrap;

	QPointer<Ui::InputField> xhttpHost;
	QPointer<Ui::InputField> xhttpPath;
	QPointer<Ui::InputField> xhttpExtra;

	QPointer<Ui::InputField> sni;
	QPointer<Ui::InputField> fpCustom;
	QPointer<Ui::InputField> alpn;
	QPointer<Ui::InputField> pcs;
	QPointer<Ui::InputField> vcn;
	QPointer<Ui::PasswordInput> pbk;
	QPointer<Ui::InputField> sid;
	QPointer<Ui::InputField> spx;
	QPointer<Ui::InputField> fragPackets;
	QPointer<Ui::InputField> fragLength;
	QPointer<Ui::InputField> fragDelay;
	QPointer<Ui::InputField> fragMaxSplit;
	QPointer<Ui::InputField> fmRaw;

	QPointer<Ui::FlatLabel> warningLabel;
	QPointer<Ui::FlatLabel> errorLabel;
};

EditorPanel::EditorPanel(
	not_null<Ui::VerticalLayout*> parent,
	std::shared_ptr<Ui::Show> show,
	Fn<void(const MTP::Vless::ParsedProfile &)> onImported)
: _d(std::make_shared<Impl>()) {
	_d->show = std::move(show);
	_d->onImported = std::move(onImported);
	const auto d = _d;

	const auto actions = parent->add(
		object_ptr<Ui::VerticalLayout>(parent));
	actions->add(
		object_ptr<Ui::RoundButton>(
			actions,
			rpl::single(Tr("Paste / Import vless:// or Xray JSON", "Импорт vless:// или Xray JSON")),
			st::defaultBoxButton),
		st::proxyEditInputPadding
	)->setClickedCallback([=] {
		ShowBatchImportBox(d->show, [=](const MTP::ProxyData &imported) {
			const auto p = MTP::Vless::Transport::ParseInput(imported.password);
			if (p.ok) {
				loadFromProfile(p);
				if (d->onImported) {
					d->onImported(p);
				}
			}
		});
	});

	d->name = AddSingleInput(parent, Tr("Profile Name", "Название профиля"), Tr("Optional remarks", "Необязательно"));
	d->uuid = AddPasswordInput(parent, u"UUID"_q, u"xxxxxxxx-xxxx-xxxx-xxxx-xxxxxxxxxxxx"_q);
	d->encryption = AddSingleInput(parent, Tr("Encryption", "Шифрование"), u"none"_q);
	d->encryption->setText(u"none"_q);

	AddFieldLabel(parent, Tr("Transport", "Транспорт"));
	d->transportGroup = std::make_shared<Ui::RadioenumGroup<int>>(0);
	parent->add(
		object_ptr<Ui::Radioenum<int>>(parent, d->transportGroup, 0, u"TCP / RAW"_q),
		st::proxyEditTypePadding);
	parent->add(
		object_ptr<Ui::Radioenum<int>>(parent, d->transportGroup, 1, u"XHTTP (splithttp)"_q),
		st::proxyEditTypePadding);

	d->tcpWrap = parent->add(object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
		parent,
		object_ptr<Ui::VerticalLayout>(parent)));
	{
		const auto tcp = d->tcpWrap->entity();
		AddFieldLabel(tcp, u"Flow"_q);
		d->flowGroup = std::make_shared<Ui::RadioenumGroup<int>>(0);
		tcp->add(object_ptr<Ui::Radioenum<int>>(tcp, d->flowGroup, 0, Tr("None", "Нет")), st::proxyEditTypePadding);
		tcp->add(object_ptr<Ui::Radioenum<int>>(tcp, d->flowGroup, 1, u"xtls-rprx-vision"_q), st::proxyEditTypePadding);
	}

	d->xhttpWrap = parent->add(object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
		parent,
		object_ptr<Ui::VerticalLayout>(parent)));
	{
		const auto xh = d->xhttpWrap->entity();
		AddFieldLabel(xh, Tr("XHTTP Mode", "Режим XHTTP"));
		d->modeGroup = std::make_shared<Ui::RadioenumGroup<int>>(0);
		xh->add(object_ptr<Ui::Radioenum<int>>(xh, d->modeGroup, 0, u"auto"_q), st::proxyEditTypePadding);
		xh->add(object_ptr<Ui::Radioenum<int>>(xh, d->modeGroup, 1, u"packet-up"_q), st::proxyEditTypePadding);
		xh->add(object_ptr<Ui::Radioenum<int>>(xh, d->modeGroup, 2, u"stream-up"_q), st::proxyEditTypePadding);
		xh->add(object_ptr<Ui::Radioenum<int>>(xh, d->modeGroup, 3, u"stream-one"_q), st::proxyEditTypePadding);
		d->xhttpHost = AddSingleInput(xh, Tr("XHTTP Host", "Host XHTTP"), u"example.com"_q);
		d->xhttpPath = AddSingleInput(xh, Tr("XHTTP Path", "Path XHTTP"), u"/"_q);
		d->xhttpExtra = AddSingleInput(xh, Tr("XHTTP Extra JSON", "Доп. JSON XHTTP (extra)"), u"{...}"_q);
	}

	AddFieldLabel(parent, Tr("Security", "Защита"));
	d->securityGroup = std::make_shared<Ui::RadioenumGroup<int>>(1);
	parent->add(object_ptr<Ui::Radioenum<int>>(parent, d->securityGroup, 0, u"TLS"_q), st::proxyEditTypePadding);
	parent->add(object_ptr<Ui::Radioenum<int>>(parent, d->securityGroup, 1, u"REALITY"_q), st::proxyEditTypePadding);

	d->sni = AddSingleInput(parent, u"SNI (Server Name)"_q, u"www.cloudflare.com"_q);

	AddFieldLabel(parent, u"uTLS Fingerprint Preset"_q);
	d->fpGroup = std::make_shared<Ui::RadioenumGroup<int>>(0);
	const QStringList fpPresets{ u"chrome"_q, u"firefox"_q, u"safari"_q, u"ios"_q, u"android"_q, u"random"_q, Tr("None / Custom", "Нет / Другой") };
	for (int i = 0; i < fpPresets.size(); ++i) {
		parent->add(object_ptr<Ui::Radioenum<int>>(parent, d->fpGroup, i, fpPresets[i]), st::proxyEditTypePadding);
	}
	d->fpCustom = AddSingleInput(parent, u"Fingerprint (fp)"_q, u"chrome"_q);
	d->fpCustom->setText(u"chrome"_q);
	d->fpGroup->setChangedCallback([=](int idx) {
		if (idx >= 0 && idx < 6) {
			d->fpCustom->setText(fpPresets[idx]);
		} else if (idx == 6) {
			d->fpCustom->setText(QString());
		}
	});

	d->tlsWrap = parent->add(object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
		parent,
		object_ptr<Ui::VerticalLayout>(parent)));
	{
		const auto tls = d->tlsWrap->entity();
		d->alpn = AddSingleInput(tls, u"ALPN"_q, u"h2,http/1.1"_q);
		d->pcs = AddSingleInput(tls, Tr("Pinned Cert SHA-256 (pcs)", "Отпечаток SHA-256 (pcs)"), u"optional"_q);
		d->vcn = AddSingleInput(tls, Tr("Verify Cert Name (vcn)", "Имя сертификата (vcn)"), u"optional"_q);
	}

	d->realityWrap = parent->add(object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
		parent,
		object_ptr<Ui::VerticalLayout>(parent)));
	{
		const auto rel = d->realityWrap->entity();
		d->pbk = AddPasswordInput(rel, Tr("REALITY Public Key (pbk)", "Публичный ключ REALITY (pbk)"), u"base64url"_q);
		d->sid = AddSingleInput(rel, Tr("REALITY Short ID (sid)", "Short ID REALITY (sid)"), u"hex"_q);
		d->spx = AddSingleInput(rel, Tr("REALITY SpiderX (spx)", "SpiderX REALITY (spx)"), u"/"_q);
	}

	AddFieldLabel(parent, Tr("Fragmentation (FinalMask)", "Фрагментация (FinalMask)"));
	d->fragGroup = std::make_shared<Ui::RadioenumGroup<int>>(0);
	parent->add(object_ptr<Ui::Radioenum<int>>(parent, d->fragGroup, 0, Tr("Off", "Выкл")), st::proxyEditTypePadding);
	parent->add(object_ptr<Ui::Radioenum<int>>(parent, d->fragGroup, 1, u"Fragment"_q), st::proxyEditTypePadding);
	parent->add(object_ptr<Ui::Radioenum<int>>(parent, d->fragGroup, 2, Tr("Custom FinalMask JSON", "Свой FinalMask JSON")), st::proxyEditTypePadding);

	d->fragFieldsWrap = parent->add(object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
		parent,
		object_ptr<Ui::VerticalLayout>(parent)));
	{
		const auto fr = d->fragFieldsWrap->entity();
		d->fragPackets = AddSingleInput(fr, Tr("Packets (e.g. tlshello, 1-3)", "Пакеты (напр. tlshello, 1-3)"), u"tlshello"_q);
		d->fragLength = AddSingleInput(fr, Tr("Fragment length (e.g. 6-12)", "Длина фрагмента (напр. 6-12)"), u"6-12"_q);
		d->fragDelay = AddSingleInput(fr, Tr("Fragment delay ms (e.g. 0)", "Задержка мс (напр. 0)"), u"0"_q);
		d->fragMaxSplit = AddSingleInput(fr, Tr("Max split (e.g. 6-12)", "Макс. разбиений (maxSplit)"), u"6-12"_q);
	}

	d->fmRawWrap = parent->add(object_ptr<Ui::SlideWrap<Ui::VerticalLayout>>(
		parent,
		object_ptr<Ui::VerticalLayout>(parent)));
	{
		const auto fmr = d->fmRawWrap->entity();
		d->fmRaw = AddSingleInput(fmr, Tr("FinalMask JSON (fm)", "FinalMask JSON (fm)"), u"{\"tcp\":[{\"type\":\"fragment\",...}]}"_q);
	}

	d->warningLabel = parent->add(
		object_ptr<Ui::FlatLabel>(parent, QString(), st::boxDividerLabel),
		st::proxyAboutPadding);
	d->warningLabel->hide();

	d->errorLabel = parent->add(
		object_ptr<Ui::FlatLabel>(parent, QString(), st::boxDividerLabel),
		st::proxyAboutPadding);
	d->errorLabel->setTextColorOverride(st::proxyRowStatusFgOffline->c);
	d->errorLabel->hide();

	const auto refreshVisibility = [=] {
		const bool isXhttp = (d->transportGroup->current() == 1);
		const bool isReality = (d->securityGroup->current() == 1);
		const int fragMode = d->fragGroup->current();
		d->tcpWrap->toggle(!isXhttp, anim::type::instant);
		d->xhttpWrap->toggle(isXhttp, anim::type::instant);
		d->tlsWrap->toggle(!isReality, anim::type::instant);
		d->realityWrap->toggle(isReality, anim::type::instant);
		d->fragFieldsWrap->toggle(fragMode == 1, anim::type::instant);
		d->fmRawWrap->toggle(fragMode == 2, anim::type::instant);
	};
	d->transportGroup->setChangedCallback([=](int) { refreshVisibility(); });
	d->securityGroup->setChangedCallback([=](int) { refreshVisibility(); });
	d->fragGroup->setChangedCallback([=](int val) {
		if (val == 1
				&& d->fragPackets->getLastText().trimmed().isEmpty()
				&& d->fragLength->getLastText().trimmed().isEmpty()
				&& d->fragDelay->getLastText().trimmed().isEmpty()
				&& d->fragMaxSplit->getLastText().trimmed().isEmpty()) {
			d->fragPackets->setText(u"tlshello"_q);
			d->fragLength->setText(u"6-12"_q);
			d->fragDelay->setText(u"0"_q);
			d->fragMaxSplit->setText(u"6-12"_q);
		} else if (val == 2 && d->fmRaw->getLastText().trimmed().isEmpty()) {
			QJsonObject s;
			const auto addIf = [&](const QString &k, const QPointer<Ui::InputField> &f) {
				const auto t = f->getLastText().trimmed();
				if (!t.isEmpty()) s.insert(k, t);
			};
			addIf(u"packets"_q, d->fragPackets);
			addIf(u"length"_q, d->fragLength);
			addIf(u"delay"_q, d->fragDelay);
			addIf(u"maxSplit"_q, d->fragMaxSplit);
			if (!s.isEmpty()) {
				QJsonObject item;
				item.insert(u"type"_q, u"fragment"_q);
				item.insert(u"settings"_q, s);
				QJsonArray arr;
				arr.append(item);
				QJsonObject fmObj;
				fmObj.insert(u"tcp"_q, arr);
				d->fmRaw->setText(QString::fromUtf8(
					QJsonDocument(fmObj).toJson(QJsonDocument::Compact)));
			}
		}
		refreshVisibility();
	});
	refreshVisibility();

	parent->add(
		object_ptr<Ui::FlatLabel>(
			parent,
			Tr(
				"Strict mode blocks direct fallback on VLESS errors. Calls (WebRTC) and WebView/Mini Apps do not traverse VLESS natively (no local proxy or TUN is created).",
				"Строгий режим блокирует прямой выход при ошибке VLESS. Звонки (WebRTC) и WebView/Mini Apps не идут через VLESS (локальный прокси и TUN не используются)."),
			st::boxDividerLabel),
		st::proxyAboutPadding);
}

void EditorPanel::loadFromData(const MTP::ProxyData &data) {
	if (data.type != MTP::ProxyData::Type::Vless || data.password.trimmed().isEmpty()) {
		return;
	}
	const auto parsed = MTP::Vless::Transport::ParseInput(data.password);
	if (parsed.ok) {
		loadFromProfile(parsed);
	}
}

void EditorPanel::loadFromProfile(const MTP::Vless::ParsedProfile &p) {
	const auto d = _d;
	d->backingJson = p.rawJson;
	d->name->setText(p.name);
	d->uuid->setText(p.uuid);
	d->encryption->setText(p.encryption.isEmpty() ? u"none"_q : p.encryption);

	const bool isXhttp = (p.network.compare(u"xhttp"_q, Qt::CaseInsensitive) == 0);
	const bool isReality = (p.security.compare(u"reality"_q, Qt::CaseInsensitive) == 0);
	d->transportGroup->setValue(isXhttp ? 1 : 0);
	d->securityGroup->setValue(isReality ? 1 : 0);
	d->flowGroup->setValue(p.flow.compare(u"xtls-rprx-vision"_q, Qt::CaseInsensitive) == 0 ? 1 : 0);

	int modeIdx = 0;
	if (p.mode == u"packet-up"_q) modeIdx = 1;
	else if (p.mode == u"stream-up"_q) modeIdx = 2;
	else if (p.mode == u"stream-one"_q) modeIdx = 3;
	d->modeGroup->setValue(modeIdx);

	d->xhttpHost->setText(p.host);
	d->xhttpPath->setText(p.path);
	d->xhttpExtra->setText(p.extraJson);
	d->sni->setText(p.sni);
	d->fpCustom->setText(p.fp);
	d->alpn->setText(p.alpnCsv);
	d->pcs->setText(p.pcs);
	d->vcn->setText(p.vcn);
	d->pbk->setText(p.pbk);
	d->sid->setText(p.sid);
	d->spx->setText(p.spx);

	int fragIdx = 0;
	if (p.fragMode == u"fragment"_q) fragIdx = 1;
	else if (p.fragMode == u"custom"_q) fragIdx = 2;
	d->fragGroup->setValue(fragIdx);
	d->fragPackets->setText(p.fragPackets);
	d->fragLength->setText(p.fragLength);
	d->fragDelay->setText(p.fragDelay);
	d->fragMaxSplit->setText(p.fragMaxSplit);
	d->fmRaw->setText(p.fmJson);

	if (!p.warnings.isEmpty()) {
		d->warningLabel->setText(p.warnings.join('\n'));
		d->warningLabel->show();
	} else {
		d->warningLabel->hide();
	}
	d->errorLabel->hide();
}

MTP::ProxyData EditorPanel::buildProxyData(const QString &host, uint32 port) {
	const auto d = _d;
	QJsonObject obj;
	if (!d->backingJson.isEmpty()) {
		const auto existing = QJsonDocument::fromJson(d->backingJson.toUtf8());
		if (existing.isObject()) {
			obj = existing.object();
		}
	}
	const auto putOpt = [&](const QString &k, const QString &v) {
		const auto t = v.trimmed();
		if (t.isEmpty()) {
			obj.remove(k);
		} else {
			obj.insert(k, t);
		}
	};

	putOpt(u"name"_q, d->name->getLastText());
	obj.insert(u"address"_q, host.trimmed());
	obj.insert(u"port"_q, qint64(port));
	obj.insert(u"uuid"_q, d->uuid->getLastText().trimmed());
	putOpt(u"encryption"_q, d->encryption->getLastText().trimmed().isEmpty()
		? u"none"_q
		: d->encryption->getLastText());

	const bool isXhttp = (d->transportGroup->current() == 1);
	const bool isReality = (d->securityGroup->current() == 1);
	obj.insert(u"network"_q, isXhttp ? u"xhttp"_q : u"raw"_q);
	obj.insert(u"security"_q, isReality ? u"reality"_q : u"tls"_q);

	if (isXhttp) {
		obj.remove(u"flow"_q);
		const QStringList modes{ u"auto"_q, u"packet-up"_q, u"stream-up"_q, u"stream-one"_q };
		obj.insert(u"mode"_q, modes[std::clamp(d->modeGroup->current(), 0, 3)]);
		putOpt(u"host"_q, d->xhttpHost->getLastText());
		putOpt(u"path"_q, d->xhttpPath->getLastText());
		const auto extraStr = d->xhttpExtra->getLastText().trimmed();
		if (extraStr.isEmpty()) {
			obj.remove(u"extra"_q);
		} else {
			QJsonParseError perr;
			const auto edoc = QJsonDocument::fromJson(extraStr.toUtf8(), &perr);
			if (perr.error != QJsonParseError::NoError || !edoc.isObject()) {
				d->errorLabel->setText(Tr("Invalid JSON in XHTTP extra field", "Некорректный JSON в поле extra XHTTP"));
				d->errorLabel->show();
				return MTP::ProxyData();
			}
			obj.insert(u"extra"_q, edoc.object());
		}
	} else {
		obj.remove(u"mode"_q);
		obj.remove(u"host"_q);
		obj.remove(u"path"_q);
		obj.remove(u"extra"_q);
		if (d->flowGroup->current() == 1) {
			obj.insert(u"flow"_q, u"xtls-rprx-vision"_q);
		} else {
			obj.remove(u"flow"_q);
		}
	}

	putOpt(u"sni"_q, d->sni->getLastText());
	putOpt(u"fp"_q, d->fpCustom->getLastText());

	if (isReality) {
		obj.remove(u"alpn"_q);
		obj.remove(u"pcs"_q);
		obj.remove(u"vcn"_q);
		putOpt(u"pbk"_q, d->pbk->getLastText());
		putOpt(u"sid"_q, d->sid->getLastText());
		putOpt(u"spx"_q, d->spx->getLastText());
	} else {
		obj.remove(u"pbk"_q);
		obj.remove(u"sid"_q);
		obj.remove(u"spx"_q);
		const auto alpnStr = d->alpn->getLastText().trimmed();
		if (alpnStr.isEmpty()) {
			obj.remove(u"alpn"_q);
		} else {
			QJsonArray arr;
			for (const auto &part : alpnStr.split(',')) {
				const auto t = part.trimmed();
				if (!t.isEmpty()) {
					arr.append(t);
				}
			}
			if (arr.isEmpty()) {
				obj.remove(u"alpn"_q);
			} else {
				obj.insert(u"alpn"_q, arr);
			}
		}
		putOpt(u"pcs"_q, d->pcs->getLastText());
		putOpt(u"vcn"_q, d->vcn->getLastText());
	}

	const int fragIdx = d->fragGroup->current();
	if (fragIdx == 1) {
		QJsonObject settings;
		const auto putS = [&](const QString &k, const QPointer<Ui::InputField> &f) {
			const auto t = f->getLastText().trimmed();
			if (!t.isEmpty()) {
				settings.insert(k, t);
			}
		};
		putS(u"packets"_q, d->fragPackets);
		putS(u"length"_q, d->fragLength);
		putS(u"delay"_q, d->fragDelay);
		putS(u"maxSplit"_q, d->fragMaxSplit);
		if (settings.isEmpty()) {
			obj.remove(u"fm"_q);
		} else {
			QJsonObject mask;
			mask.insert(u"type"_q, u"fragment"_q);
			mask.insert(u"settings"_q, settings);
			QJsonArray tcpArr;
			tcpArr.append(mask);
			QJsonObject fmObj;
			fmObj.insert(u"tcp"_q, tcpArr);
			obj.insert(u"fm"_q, fmObj);
		}
	} else if (fragIdx == 2) {
		const auto fmStr = d->fmRaw->getLastText().trimmed();
		if (fmStr.isEmpty()) {
			obj.remove(u"fm"_q);
		} else {
			QJsonParseError perr;
			const auto fdoc = QJsonDocument::fromJson(fmStr.toUtf8(), &perr);
			if (perr.error != QJsonParseError::NoError || !fdoc.isObject()) {
				d->errorLabel->setText(Tr("Invalid JSON in FinalMask (fm) field", "Некорректный JSON в поле FinalMask (fm)"));
				d->errorLabel->show();
				return MTP::ProxyData();
			}
			obj.insert(u"fm"_q, fdoc.object());
		}
	} else {
		obj.remove(u"fm"_q);
	}

	const auto compact = QString::fromUtf8(
		QJsonDocument(obj).toJson(QJsonDocument::Compact));
	const auto val = MTP::Vless::Transport::ValidateConfig(compact);
	if (!val.ok) {
		d->errorLabel->setText(val.error);
		d->errorLabel->show();
		return MTP::ProxyData();
	}
	d->errorLabel->hide();
	if (!val.warnings.isEmpty()) {
		d->warningLabel->setText(val.warnings.join('\n'));
		d->warningLabel->show();
	} else {
		d->warningLabel->hide();
	}
	d->backingJson = val.normalizedJson;

	const auto parsed = MTP::Vless::Transport::ParseInput(val.normalizedJson);
	MTP::ProxyData out;
	out.type = MTP::ProxyData::Type::Vless;
	out.host = parsed.address;
	out.port = parsed.port;
	out.user = parsed.name.isEmpty()
		? MTP::Vless::Transport::SummaryBadge(parsed)
		: (parsed.name + u" ("_q + MTP::Vless::Transport::SummaryBadge(parsed) + ')');
	out.password = val.normalizedJson;
	return out;
}

} // namespace VlessUi
