/*
This file is part of VlessGram Desktop.
*/
#pragma once

#include "data/data_peer_id.h"

#include <QtCore/QString>
#include <rpl/producer.h>

namespace Main {
class Session;
} // namespace Main

namespace Ayu {

[[nodiscard]] QString Tr(const char *en, const char *ru);

namespace Settings {

[[nodiscard]] bool DontReadMessages();
void SetDontReadMessages(bool value);

[[nodiscard]] bool DontReadStories();
void SetDontReadStories(bool value);

[[nodiscard]] bool DontSendOnline();
void SetDontSendOnline(bool value, Main::Session *session = nullptr);

[[nodiscard]] bool DontSendTyping();
void SetDontSendTyping(bool value);

[[nodiscard]] bool MarkReadAfterSend();
void SetMarkReadAfterSend(bool value);

[[nodiscard]] bool ReadLocally();
void SetReadLocally(bool value);

[[nodiscard]] bool IsGhostModeEnabled();
void SetGhostModeEnabled(bool enabled, Main::Session *session = nullptr);
void ToggleGhostMode(Main::Session *session = nullptr);
[[nodiscard]] rpl::producer<bool> GhostModeValue();

[[nodiscard]] bool SaveDeletedMessages();
void SetSaveDeletedMessages(bool value);

[[nodiscard]] bool ShowDeletedMark();
void SetShowDeletedMark(bool value);

[[nodiscard]] bool SaveMessagesHistory();
void SetSaveMessagesHistory(bool value);

[[nodiscard]] bool AskBeforeSticker();
void SetAskBeforeSticker(bool value);

[[nodiscard]] bool AskBeforeGif();
void SetAskBeforeGif(bool value);

[[nodiscard]] bool AskBeforeVoice();
void SetAskBeforeVoice(bool value);

[[nodiscard]] bool AskBeforeCall();
void SetAskBeforeCall(bool value);

[[nodiscard]] bool HideSponsored();
void SetHideSponsored(bool value);

[[nodiscard]] bool StreamerMode();
void SetStreamerMode(bool value);
[[nodiscard]] rpl::producer<bool> StreamerModeValue();

[[nodiscard]] bool BypassNoForwards();
void SetBypassNoForwards(bool value);

[[nodiscard]] rpl::producer<> SettingsChanges();

void AllowReadAfterSend(PeerId peer);
void AllowManualRead(PeerId peer);
[[nodiscard]] bool ShouldBlockReadMessages(
	PeerId peer,
	bool consumeAllowed = false);

void ScheduleForceOffline(Main::Session *session);
void UnloadSession(Main::Session *session);

[[nodiscard]] bool KeepBackgroundAntiDelete();
void SetKeepBackgroundAntiDelete(bool value);

} // namespace Settings
} // namespace Ayu
