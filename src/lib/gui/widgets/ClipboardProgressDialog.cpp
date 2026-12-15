/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "ClipboardProgressDialog.h"

#include <QCloseEvent>
#include <QHBoxLayout>
#include <QIcon>
#include <QLabel>
#include <QProgressBar>
#include <QTimer>
#include <QVBoxLayout>

namespace {

QString formatBytes(qint64 bytes)
{
  return QStringLiteral("%1 MB").arg(static_cast<double>(bytes) / 1024.0 / 1024.0, 0, 'f', 1);
}

} // namespace

ClipboardProgressDialog::ClipboardProgressDialog(QWidget *parent)
    : QDialog{parent},
      m_prepareTimer{new QTimer(this)},
      m_closeTimer{new QTimer(this)}
{
  setWindowTitle(tr("File transfer"));
  setModal(false);
  // A separate top level window: it must stay visible while the user is
  // working in another application (the file manager they copied from).
  setWindowFlags(Qt::Dialog | Qt::WindowTitleHint | Qt::WindowCloseButtonHint | Qt::WindowStaysOnTopHint);

  auto *layout = new QVBoxLayout(this);
  layout->setSpacing(10);
  layout->addWidget(createRow(m_sending, QIcon::fromTheme(QStringLiteral("cloud-upload"))));
  layout->addWidget(createRow(m_receiving, QIcon::fromTheme(QStringLiteral("cloud-download"))));

  m_prepareTimer->setSingleShot(true);
  connect(m_prepareTimer, &QTimer::timeout, this, [this] {
    if (m_sending.preparing) {
      showWindow();
    }
  });

  m_closeTimer->setSingleShot(true);
  connect(m_closeTimer, &QTimer::timeout, this, [this] {
    hide();
    resetRow(m_sending);
    resetRow(m_receiving);
  });
}

QWidget *ClipboardProgressDialog::createRow(Row &row, const QIcon &icon)
{
  auto *box = new QWidget(this);
  auto *layout = new QHBoxLayout(box);
  layout->setContentsMargins(0, 0, 0, 0);

  auto *iconLabel = new QLabel(box);
  iconLabel->setPixmap(icon.pixmap(QSize(32, 32)));
  layout->addWidget(iconLabel, 0, Qt::AlignTop);

  auto *right = new QVBoxLayout;
  right->setSpacing(2);
  row.title = new QLabel(box);
  row.bar = new QProgressBar(box);
  row.bar->setTextVisible(false);
  row.bar->setRange(0, 100);
  row.status = new QLabel(box);
  right->addWidget(row.title);
  right->addWidget(row.bar);
  right->addWidget(row.status);
  layout->addLayout(right, 1);

  box->hide();
  row.box = box;
  return box;
}

bool ClipboardProgressDialog::isSending(const QString &direction) const
{
  return direction == QStringLiteral("sending");
}

ClipboardProgressDialog::Row &ClipboardProgressDialog::rowFor(const QString &direction)
{
  return isSending(direction) ? m_sending : m_receiving;
}

void ClipboardProgressDialog::resetRow(Row &row)
{
  row.active = false;
  row.preparing = false;
  row.done = false;
  row.total = 0;
  row.box->hide();
  row.bar->setRange(0, 100);
  row.bar->setValue(0);
  row.title->clear();
  row.status->clear();
}

void ClipboardProgressDialog::updateTitle(Row &row)
{
  if (row.preparing) {
    row.title->setText(tr("Preparing files to share…"));
    return;
  }
  const bool sending = &row == &m_sending;
  const QString &peer = sending ? m_sendingPeer : m_receivingPeer;
  if (sending) {
    row.title->setText(peer.isEmpty() ? tr("Sending files") : tr("Sending files to %1").arg(peer));
  } else {
    row.title->setText(peer.isEmpty() ? tr("Receiving files") : tr("Receiving files from %1").arg(peer));
  }
}

void ClipboardProgressDialog::showWindow()
{
  if (isHidden()) {
    show();
  }
  raise();
}

void ClipboardProgressDialog::showPreparing()
{
  // Reading and packing the files happens before the transfer starts. Only
  // show it when it takes a moment: a single small file packs instantly and
  // must not flash a window.
  m_closeTimer->stop();
  if (m_sending.done || m_sending.preparing || !m_sending.active) {
    resetRow(m_sending);
    m_sending.active = true;
    m_sending.preparing = true;
    m_sending.box->show();
    m_sending.bar->setRange(0, 0);
    updateTitle(m_sending);
  }
  if (isVisible()) {
    showWindow();
  } else {
    m_prepareTimer->start(kPrepareDelayMs);
  }
}

void ClipboardProgressDialog::startTransfer(const QString &direction, qint64 total, const QString &peer)
{
  Row &row = rowFor(direction);
  if (total < kMinVisibleBytes) {
    // Not worth a window; a preparing state for this transfer is dropped too.
    if (row.preparing) {
      resetRow(row);
    }
    return;
  }

  m_prepareTimer->stop();
  m_closeTimer->stop();
  resetRow(row);
  if (isSending(direction)) {
    m_sendingPeer = peer;
  } else {
    m_receivingPeer = peer;
  }
  row.active = true;
  row.total = total;
  row.box->show();
  updateTitle(row);
  row.bar->setRange(0, 100);
  row.bar->setValue(0);
  row.status->setText(tr("%1 / %2 (0%)").arg(formatBytes(0), formatBytes(total)));
  showWindow();
}

void ClipboardProgressDialog::updateTransfer(
    const QString &direction, qint64 sent, qint64 total, const QString &peer
)
{
  Row &row = rowFor(direction);
  if (row.done) {
    return;
  }
  if (!row.active) {
    // The start message can be missed; the first progress report is enough.
    startTransfer(direction, total, peer);
    if (!row.active) {
      return;
    }
  }
  if (total <= 0) {
    return;
  }
  if (row.preparing) {
    row.preparing = false;
    row.total = total;
    row.bar->setRange(0, 100);
    row.bar->setValue(0);
    updateTitle(row);
  }
  const qint64 clamped = qBound<qint64>(0, sent, total);
  const int percent = static_cast<int>(clamped * 100 / total);
  row.bar->setValue(percent);
  row.status->setText(tr("%1 / %2 (%3%)").arg(formatBytes(clamped), formatBytes(total)).arg(percent));
}

void ClipboardProgressDialog::finishTransferInternal(Row &row)
{
  row.active = false;
  row.preparing = false;
  row.done = true;
  row.bar->setRange(0, 100);
  row.bar->setValue(100);
  row.status->setText(tr("Done"));
}

void ClipboardProgressDialog::finishTransfer(const QString &direction, const QString &peer)
{
  Q_UNUSED(peer);
  Row &row = rowFor(direction);
  if (row.preparing) {
    // Preparing failed (or the files were refused): nothing was transferred.
    resetRow(row);
    if (!m_sending.active && !m_receiving.active) {
      hide();
    }
    return;
  }
  if (!row.active) {
    return;
  }
  finishTransferInternal(row);

  // Report the completion right away, also when the user hid the window while
  // the transfer was running, then close after a moment.
  showWindow();
  scheduleClose();
}

void ClipboardProgressDialog::scheduleClose()
{
  if (m_sending.active || m_receiving.active) {
    return;
  }
  m_closeTimer->start(kCloseDelayMs);
}

void ClipboardProgressDialog::showAgain()
{
  if (m_sending.active || m_receiving.active || m_sending.done || m_receiving.done) {
    showWindow();
  }
}

void ClipboardProgressDialog::closeEvent(QCloseEvent *event)
{
  // Closing only hides the window: a running transfer keeps its state so the
  // user can reopen it from the status bar.
  event->ignore();
  hide();
}

void ClipboardProgressDialog::reject()
{
  hide();
}
