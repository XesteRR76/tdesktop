/*
This file is part of VlessGram Desktop.
*/
#include "ayu/ayu_settings.h"

#include "api/api_updates.h"
#include "apiwrap.h"
#include "base/flat_map.h"
#include "base/timer.h"
#include "core/application.h"
#include "core/core_settings.h"
#include "lang/lang_instance.h"
#include "main/main_session.h"

#include <crl/crl_time.h>
#include <QtCore/QLocale>
#include <rpl/distinct_until_changed.h>
#include <rpl/event_stream.h>
#include <rpl/map.h>
#include <rpl/then.h>

#include <memory>

namespace Ayu {
namespace {

constexpr auto kKeyDontReadMessages = "ayu_ghost_dont_read_messages";
constexpr auto kKeyDontReadStories = "ayu_ghost_dont_read_stories";
constexpr auto kKeyDontSendOnline = "ayu_ghost_dont_send_online";
constexpr auto kKeyDontSendTyping = "ayu_ghost_dont_send_typing";
constexpr auto kKeyMarkReadAfterSend = "ayu_ghost_mark_read_after_send_v2";
constexpr auto kKeyReadLocally = "ayu_ghost_read_locally";
constexpr auto kKeyGhostMask = "ayu_ghost_master_mask";

constexpr auto kKeySaveDeletedMessages = "ayu_save_deleted_messages";
constexpr auto kKeyKeepBackgroundAntiDelete = "ayu_bg_antidelete_tray";
constexpr auto kKeyShowDeletedMark = "ayu_show_deleted_mark";
constexpr auto kKeySaveMessagesHistory = "ayu_save_messages_history";

constexpr auto kKeyAskBeforeSticker = "ayu_ask_sticker";
constexpr auto kKeyAskBeforeGif = "ayu_ask_gif";
constexpr auto kKeyAskBeforeVoice = "ayu_ask_voice";
constexpr auto kKeyAskBeforeCall = "ayu_ask_call";

constexpr auto kKeyHideSponsored = "ayu_hide_sponsored";
constexpr auto kKeyStreamerMode = "ayu_streamer_mode";
constexpr auto kKeyBypassNoForwards = "ayu_bypass_no_forwards";

constexpr auto kMaskReadMessages = 1 << 0;
constexpr auto kMaskReadStories = 1 << 1;
constexpr auto kMaskSendOnline = 1 << 2;
constexpr auto kMaskSendTyping = 1 << 3;
constexpr auto kDefaultGhostMask =
	kMaskReadMessages | kMaskReadStories | kMaskSendOnline | kMaskSendTyping;

rpl::event_stream<> &ChangesStream() {
	static auto stream = rpl::event_stream<>();
	return stream;
}

base::flat_map<PeerId, crl::time> &AllowedReadPeers() {
	static auto peers = base::flat_map<PeerId, crl::time>();
	return peers;
}

base::flat_map<PeerId, crl::time> &ManualReadPeers() {
	static auto peers = base::flat_map<PeerId, crl::time>();
	return peers;
}

base::flat_map<not_null<Main::Session*>, std::unique_ptr<base::Timer>> &ForceOfflineTimers() {
	static auto timers = base::flat_map<
		not_null<Main::Session*>,
		std::unique_ptr<base::Timer>>();
	return timers;
}

void WriteBool(std::string_view key, bool value) {
	Core::App().settings().writePref<bool>(key, value);
	ChangesStream().fire({});
}

[[nodiscard]] int ComputeCurrentGhostMask() {
	auto mask = 0;
	if (Settings::DontReadMessages()) mask |= kMaskReadMessages;
	if (Settings::DontReadStories()) mask |= kMaskReadStories;
	if (Settings::DontSendOnline()) mask |= kMaskSendOnline;
	if (Settings::DontSendTyping()) mask |= kMaskSendTyping;
	return mask;
}

void RefreshOnlineIfNeeded(Main::Session *session) {
	if (session) {
		session->updates().updateOnline();
		if (Settings::DontSendOnline()) {
			session->api().request(
				MTPaccount_UpdateStatus(MTP_boolTrue())).send();
		}
	}
}

} // namespace

QString Tr(const char *en, const char *ru) {
	const auto id = Lang::GetInstance().id();
	const auto isRu = id.startsWith(u"ru"_q, Qt::CaseInsensitive)
		|| (id.isEmpty() && QLocale::system().language() == QLocale::Russian);
	return isRu ? QString::fromUtf8(ru) : QString::fromUtf8(en);
}

namespace Settings {

bool DontReadMessages() {
	return Core::App().settings().readPref<bool>(kKeyDontReadMessages, false);
}

void SetDontReadMessages(bool value) {
	WriteBool(kKeyDontReadMessages, value);
}

bool DontReadStories() {
	return Core::App().settings().readPref<bool>(kKeyDontReadStories, false);
}

void SetDontReadStories(bool value) {
	WriteBool(kKeyDontReadStories, value);
}

bool DontSendOnline() {
	return Core::App().settings().readPref<bool>(kKeyDontSendOnline, false);
}

void SetDontSendOnline(bool value, Main::Session *session) {
	WriteBool(kKeyDontSendOnline, value);
	RefreshOnlineIfNeeded(session);
}

bool DontSendTyping() {
	return Core::App().settings().readPref<bool>(kKeyDontSendTyping, false);
}

void SetDontSendTyping(bool value) {
	WriteBool(kKeyDontSendTyping, value);
}

bool MarkReadAfterSend() {
	return Core::App().settings().readPref<bool>(kKeyMarkReadAfterSend, false);
}

void SetMarkReadAfterSend(bool value) {
	WriteBool(kKeyMarkReadAfterSend, value);
}

bool ReadLocally() {
	return Core::App().settings().readPref<bool>(kKeyReadLocally, false);
}

void SetReadLocally(bool value) {
	WriteBool(kKeyReadLocally, value);
}

bool IsGhostModeEnabled() {
	return ComputeCurrentGhostMask() != 0;
}

void SetGhostModeEnabled(bool enabled, Main::Session *session) {
	auto &settings = Core::App().settings();
	if (enabled) {
		auto mask = settings.readPref<int>(kKeyGhostMask, kDefaultGhostMask);
		if (mask == 0) {
			mask = kDefaultGhostMask;
		}
		settings.writePref<bool>(
			kKeyDontReadMessages,
			(mask & kMaskReadMessages) != 0);
		settings.writePref<bool>(
			kKeyDontReadStories,
			(mask & kMaskReadStories) != 0);
		settings.writePref<bool>(
			kKeyDontSendOnline,
			(mask & kMaskSendOnline) != 0);
		settings.writePref<bool>(
			kKeyDontSendTyping,
			(mask & kMaskSendTyping) != 0);
	} else {
		const auto currentMask = ComputeCurrentGhostMask();
		if (currentMask != 0) {
			settings.writePref<int>(kKeyGhostMask, currentMask);
		}
		settings.writePref<bool>(kKeyDontReadMessages, false);
		settings.writePref<bool>(kKeyDontReadStories, false);
		settings.writePref<bool>(kKeyDontSendOnline, false);
		settings.writePref<bool>(kKeyDontSendTyping, false);
	}
	ChangesStream().fire({});
	RefreshOnlineIfNeeded(session);
}

void ToggleGhostMode(Main::Session *session) {
	SetGhostModeEnabled(!IsGhostModeEnabled(), session);
}

rpl::producer<bool> GhostModeValue() {
	return rpl::single(rpl::empty)
		| rpl::then(ChangesStream().events())
		| rpl::map([] { return IsGhostModeEnabled(); });
}

bool SaveDeletedMessages() {
	return Core::App().settings().readPref<bool>(
		kKeySaveDeletedMessages,
		true);
}

void SetSaveDeletedMessages(bool value) {
	WriteBool(kKeySaveDeletedMessages, value);
}

bool ShowDeletedMark() {
	return Core::App().settings().readPref<bool>(kKeyShowDeletedMark, true);
}

void SetShowDeletedMark(bool value) {
	WriteBool(kKeyShowDeletedMark, value);
}

bool SaveMessagesHistory() {
	return Core::App().settings().readPref<bool>(
		kKeySaveMessagesHistory,
		true);
}

void SetSaveMessagesHistory(bool value) {
	WriteBool(kKeySaveMessagesHistory, value);
}

bool AskBeforeSticker() {
	return Core::App().settings().readPref<bool>(kKeyAskBeforeSticker, false);
}

void SetAskBeforeSticker(bool value) {
	WriteBool(kKeyAskBeforeSticker, value);
}

bool AskBeforeGif() {
	return Core::App().settings().readPref<bool>(kKeyAskBeforeGif, false);
}

void SetAskBeforeGif(bool value) {
	WriteBool(kKeyAskBeforeGif, value);
}

bool AskBeforeVoice() {
	return Core::App().settings().readPref<bool>(kKeyAskBeforeVoice, false);
}

void SetAskBeforeVoice(bool value) {
	WriteBool(kKeyAskBeforeVoice, value);
}

bool AskBeforeCall() {
	return Core::App().settings().readPref<bool>(kKeyAskBeforeCall, false);
}

void SetAskBeforeCall(bool value) {
	WriteBool(kKeyAskBeforeCall, value);
}

bool HideSponsored() {
	return Core::App().settings().readPref<bool>(kKeyHideSponsored, true);
}

void SetHideSponsored(bool value) {
	WriteBool(kKeyHideSponsored, value);
}

bool StreamerMode() {
	return Core::App().settings().readPref<bool>(kKeyStreamerMode, false);
}

void SetStreamerMode(bool value) {
	WriteBool(kKeyStreamerMode, value);
}

rpl::producer<bool> StreamerModeValue() {
	return rpl::single(rpl::empty)
		| rpl::then(ChangesStream().events())
		| rpl::map([] { return StreamerMode(); });
}

bool BypassNoForwards() {
	return Core::App().settings().readPref<bool>(kKeyBypassNoForwards, false);
}

void SetBypassNoForwards(bool value) {
	WriteBool(kKeyBypassNoForwards, value);
}

rpl::producer<> SettingsChanges() {
	return ChangesStream().events();
}

void AllowReadAfterSend(PeerId peer) {
	if (!peer || !DontReadMessages() || !MarkReadAfterSend()) {
		return;
	}
	AllowedReadPeers()[peer] = crl::now() + 10 * crl::time(1000);
}

void AllowManualRead(PeerId peer) {
	if (!peer) {
		return;
	}
	ManualReadPeers()[peer] = crl::now() + 10 * crl::time(1000);
}

bool ShouldBlockReadMessages(PeerId peer, bool consumeAllowed) {
	if (!DontReadMessages()) {
		return false;
	}
	if (peer) {
		auto &manual = ManualReadPeers();
		const auto m = manual.find(peer);
		if (m != manual.end()) {
			const auto valid = (crl::now() <= m->second);
			if (consumeAllowed || !valid) {
				manual.remove(peer);
			}
			if (valid) {
				return false;
			}
		}
	}
	if (!peer || !MarkReadAfterSend()) {
		return true;
	}
	auto &peers = AllowedReadPeers();
	const auto i = peers.find(peer);
	if (i == peers.end()) {
		return true;
	}
	const auto valid = (crl::now() <= i->second);
	if (consumeAllowed || !valid) {
		peers.remove(peer);
	}
	return !valid;
}

void ScheduleForceOffline(Main::Session *session) {
	if (!session || !DontSendOnline()) {
		return;
	}
	const auto ptr = not_null<Main::Session*>(session);
	auto &timers = ForceOfflineTimers();
	auto i = timers.find(ptr);
	if (i == timers.end()) {
		auto timer = std::make_unique<base::Timer>([ptr] {
			if (DontSendOnline()) {
				ptr->api().request(
					MTPaccount_UpdateStatus(MTP_boolTrue())).send();
			}
		});
		i = timers.emplace(ptr, std::move(timer)).first;
	}
	i->second->callOnce(350);
}

void UnloadSession(Main::Session *session) {
	if (!session) {
		return;
	}
	const auto ptr = not_null<Main::Session*>(session);
	auto &timers = ForceOfflineTimers();
	if (const auto i = timers.find(ptr); i != timers.end()) {
		if (i->second) {
			i->second->cancel();
		}
		timers.erase(i);
	}
}

bool KeepBackgroundAntiDelete() {
	return Core::App().settings().readPref<bool>(
		kKeyKeepBackgroundAntiDelete,
		true);
}

void SetKeepBackgroundAntiDelete(bool value) {
	WriteBool(kKeyKeepBackgroundAntiDelete, value);
}

} // namespace Settings
} // namespace Ayu
