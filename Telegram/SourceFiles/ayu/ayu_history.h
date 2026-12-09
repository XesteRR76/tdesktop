/*
This file is part of VlessGram Desktop.
*/
#pragma once

#include "data/data_msg_id.h"
#include "data/data_peer_id.h"

#include <QtCore/QString>

#include <vector>

class HistoryItem;

namespace Main {
class Session;
} // namespace Main

namespace Window {
class SessionController;
} // namespace Window

namespace Ayu::History {

struct EditRevision {
	QString text;
	QString mediaSummary;
	TimeId editedAt = 0;
};

struct DeletedEntry {
	FullMsgId fullId;
	PeerId peerId;
	UserId fromId;
	QString peerTitle;
	QString senderName;
	QString text;
	QString mediaSummary;
	TimeId date = 0;
	TimeId deletedAt = 0;
};

void InitSession(not_null<Main::Session*> session);
void UnloadSession(not_null<Main::Session*> session);

void RecordDeleted(
	not_null<Main::Session*> session,
	not_null<HistoryItem*> item);
void EraseDeleted(not_null<Main::Session*> session, FullMsgId id);
void ClearDeleted(
	not_null<Main::Session*> session,
	PeerId peerId = PeerId(0));
[[nodiscard]] bool IsDeleted(not_null<const HistoryItem*> item);
[[nodiscard]] std::vector<DeletedEntry> DeletedMessagesFor(
	not_null<Main::Session*> session,
	PeerId peerId = PeerId(0));

void CaptureEditBefore(
	not_null<HistoryItem*> item,
	QString &outOldText,
	QString &outOldMedia);
void RecordEditAfter(
	not_null<HistoryItem*> item,
	const QString &oldText,
	const QString &oldMedia);
[[nodiscard]] bool HasEditHistory(not_null<const HistoryItem*> item);
[[nodiscard]] std::vector<EditRevision> EditRevisionsFor(
	not_null<const HistoryItem*> item);

void ShowEditHistoryBox(
	not_null<Window::SessionController*> controller,
	not_null<HistoryItem*> item);
void ShowDeletedArchiveBox(
	not_null<Window::SessionController*> controller,
	PeerId filterPeerId = PeerId(0));

} // namespace Ayu::History
