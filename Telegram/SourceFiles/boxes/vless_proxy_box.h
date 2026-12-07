#pragma once

#include "mtproto/mtproto_proxy_data.h"
#include "mtproto/vless/vless_transport.h"

#include <memory>

namespace Ui {
class BoxContent;
class GenericBox;
class Show;
class VerticalLayout;
} // namespace Ui

namespace Core {
class SettingsProxy;
} // namespace Core

namespace VlessUi {

[[nodiscard]] bool IsRussianUi();
[[nodiscard]] QString Tr(const char *en, const char *ru);

void ShowBatchImportBox(
	std::shared_ptr<Ui::Show> show,
	Fn<void(const MTP::ProxyData &)> addProxy);

void ShowDiagnosticsBox(
	std::shared_ptr<Ui::Show> show,
	const Core::SettingsProxy &settings);

void ShowProbeBox(
	std::shared_ptr<Ui::Show> show,
	const QString &configJson);

class EditorPanel final {
public:
	EditorPanel(
		not_null<Ui::VerticalLayout*> parent,
		std::shared_ptr<Ui::Show> show,
		Fn<void(const MTP::Vless::ParsedProfile &)> onImported);

	void loadFromData(const MTP::ProxyData &data);
	void loadFromProfile(const MTP::Vless::ParsedProfile &profile);
	[[nodiscard]] MTP::ProxyData buildProxyData(
		const QString &host,
		uint32 port);

private:
	struct Impl;
	std::shared_ptr<Impl> _d;
};

} // namespace VlessUi
