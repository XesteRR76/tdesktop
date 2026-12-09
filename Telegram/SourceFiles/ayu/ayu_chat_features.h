/*
This file is part of VlessGram Desktop.
*/
#pragma once

#include "data/data_peer_id.h"

#include <QtCore/QString>
#include <rpl/producer.h>

class ChannelData;
class PeerData;

namespace Main {
class Session;
} // namespace Main

namespace Window {
class SessionController;
} // namespace Window

namespace Ayu::ChatFeatures {

void UnloadSession(not_null<Main::Session*> session);
[[nodiscard]] rpl::producer<> Changes();

[[nodiscard]] bool IsBottomPinned(
	not_null<Main::Session*> session,
	PeerId peerId);
[[nodiscard]] int BottomPinOrder(
	not_null<Main::Session*> session,
	PeerId peerId);
void ToggleBottomPin(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> peer);

[[nodiscard]] bool IsWriteLocked(
	not_null<Main::Session*> session,
	PeerId peerId);
[[nodiscard]] QString FormatWriteLockBanner(
	not_null<Main::Session*> session,
	PeerId peerId);
void ShowWriteLockPickerBox(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> peer);
void ShowSelfWriteLocksBox(
	not_null<Window::SessionController*> controller);

[[nodiscard]] bool IsSuperArchived(
	not_null<Main::Session*> session,
	PeerId peerId);
[[nodiscard]] bool IsSpamChannel(
	not_null<Main::Session*> session,
	PeerId peerId);
[[nodiscard]] bool IsHiddenFromMainList(
	not_null<Main::Session*> session,
	PeerId peerId);

void LockAllSuperArchives();
void PromptToggleSuperArchive(
	not_null<Window::SessionController*> controller,
	not_null<PeerData*> peer);
void PromptOpenSuperArchive(
	not_null<Window::SessionController*> controller);

void ToggleSpamChannel(
	not_null<Window::SessionController*> controller,
	not_null<ChannelData*> channel);
void ShowSpamChannelsBox(
	not_null<Window::SessionController*> controller);

} // namespace Ayu::ChatFeatures
