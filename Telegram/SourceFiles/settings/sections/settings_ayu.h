/*
This file is part of VlessGram Desktop.
*/
#pragma once

#include "settings/settings_common_session.h"

namespace Settings {

class AyuSection final : public Section<AyuSection> {
public:
	AyuSection(
		QWidget *parent,
		not_null<Window::SessionController*> controller);

	[[nodiscard]] rpl::producer<QString> title() override;

private:
	void setupContent();

};

[[nodiscard]] Type AyuId();

} // namespace Settings
