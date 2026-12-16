/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#pragma once

#include <QDialog>
#include <QIcon>

class QLabel;
class QProgressBar;
class QTimer;
class QToolButton;
class QWidget;

//! One small notice in the corner that shows the file transfers of this computer.
//!
//! The core reports every 64 KiB chunk of a transfer. Turning each of those
//! into a tray balloon queued minutes of stale progress after the transfer
//! had already finished, so the notice is shown once per file transfer
//! instead: it has a progress bar per direction, the user may hide it while
//! it runs and bring it back from the status bar, and it closes itself five
//! seconds after the last transfer completed. It never activates or takes the
//! keyboard focus: it is placed in a corner without interrupting what the user
//! is typing in.
class ClipboardProgressDialog : public QDialog
{
  Q_OBJECT

public:
  explicit ClipboardProgressDialog(QWidget *parent = nullptr);

  //! The local clipboard holds files that are still being read and packed.
  void showPreparing();
  //! The read is over without a transfer (unchanged clipboard, refused, ...).
  void cancelPreparing();

  //! A transfer between the two computers starts, advances or completes.
  void startTransfer(const QString &direction, qint64 total, const QString &peer);
  void updateTransfer(const QString &direction, qint64 sent, qint64 total, const QString &peer);
  void finishTransfer(const QString &direction, const QString &peer);
  //! Shows a failure in red (title unchanged, row red + error icon) until closed.
  void failTransfer(const QString &direction, const QString &peer, const QString &reason);
  //! The transfer was cancelled (by the user): drops the row without the red state.
  void cancelTransfer(const QString &direction);

  //! Brings the window back after the user hid it.
  void showAgain();

Q_SIGNALS:
  //! The user pressed Cancel while a transfer was running.
  void cancelRequested();

protected:
  void closeEvent(QCloseEvent *event) override;
  void reject() override;

private:
  struct Row
  {
    QWidget *box = nullptr;
    QLabel *icon = nullptr;
    QIcon baseIcon;
    QLabel *title = nullptr;
    QLabel *status = nullptr;
    QProgressBar *bar = nullptr;
    bool active = false;
    bool preparing = false;
    bool done = false;
    bool failed = false;
    qint64 total = 0;
  };

  QWidget *createRow(Row &row, const QIcon &icon);
  Row &rowFor(const QString &direction);
  bool isSending(const QString &direction) const;
  void resetRow(Row &row);
  void updateTitle(Row &row);
  void updateCancelButton();
  bool hasActiveRow() const;
  static QString failureText(const QString &reason);
  void showWindow();
  void placeInCorner();
  void keepInCorner();
  void scheduleClose();
  void finishTransferInternal(Row &row);

  //! Transfers smaller than this are not worth a window (matches the core threshold).
  static constexpr qint64 kMinVisibleBytes = 1024 * 1024;
  //! Packing a small file list finishes well within this, so it stays silent.
  static constexpr int kPrepareDelayMs = 300;
  //! A read that never finishes must not leave the notice on screen for ever.
  static constexpr int kPrepareTimeoutMs = 20000;
  static constexpr int kCloseDelayMs = 5000;
  //! Gap between the notice and the edge of the screen.
  static constexpr int kCornerMargin = 16;

  Row m_sending;
  Row m_receiving;
  QString m_sendingPeer;
  QString m_receivingPeer;
  bool m_preparingPending = false;
  QToolButton *m_cancelButton = nullptr;
  QTimer *m_prepareTimer = nullptr;
  QTimer *m_prepareTimeout = nullptr;
  QTimer *m_closeTimer = nullptr;
};
