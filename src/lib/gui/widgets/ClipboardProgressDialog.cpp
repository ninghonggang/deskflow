/*
 * Deskflow -- mouse and keyboard sharing utility
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "ClipboardProgressDialog.h"

#include <QCloseEvent>
#include <QCursor>
#include <QFont>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QLabel>
#include <QProgressBar>
#include <QScreen>
#include <QTimer>
#include <QToolButton>
#include <QVBoxLayout>

namespace {

QString formatBytes(qint64 bytes)
{
  return QStringLiteral("%1 MB").arg(static_cast<double>(bytes) / 1024.0 / 1024.0, 0, 'f', 1);
}

} // namespace

ClipboardProgressDialog::ClipboardProgressDialog(QWidget *parent)
    : QDialog{
          parent, Qt::Tool | Qt::FramelessWindowHint | Qt::WindowStaysOnTopHint | Qt::WindowDoesNotAcceptFocus
      },
      m_prepareTimer{new QTimer(this)},
      m_prepareTimeout{new QTimer(this)},
      m_closeTimer{new QTimer(this)}
{
  setWindowTitle(tr("File transfer"));
  setModal(false);
  // A notice in a corner: it must neither activate nor take the keyboard focus
  // from the application the user is typing in, and it has to stay visible
  // while another application is in front.
  setAttribute(Qt::WA_ShowWithoutActivating, true);
  setAttribute(Qt::WA_MacAlwaysShowToolWindow, true);
  setFocusPolicy(Qt::NoFocus);

  auto *layout = new QVBoxLayout(this);
  layout->setContentsMargins(14, 10, 14, 12);
  layout->setSpacing(8);

  auto *header = new QHBoxLayout;
  header->setSpacing(6);
  auto *heading = new QLabel(tr("File transfer"), this);
  auto headingFont = heading->font();
  headingFont.setBold(true);
  heading->setFont(headingFont);
  header->addWidget(heading);
  header->addStretch(1);

  auto *hideButton = new QToolButton(this);
  hideButton->setAutoRaise(true);
  hideButton->setFocusPolicy(Qt::NoFocus);
  hideButton->setCursor(Qt::PointingHandCursor);
  hideButton->setText(QStringLiteral("\u2715"));
  hideButton->setToolTip(tr("Hide"));
  connect(hideButton, &QToolButton::clicked, this, &QDialog::hide);
  header->addWidget(hideButton);
  layout->addLayout(header);

  layout->addWidget(createRow(m_sending, QIcon::fromTheme(QStringLiteral("cloud-upload"))));
  layout->addWidget(createRow(m_receiving, QIcon::fromTheme(QStringLiteral("cloud-download"))));

  m_prepareTimer->setSingleShot(true);
  connect(m_prepareTimer, &QTimer::timeout, this, [this] {
    if (!m_preparingPending) {
      return;
    }
    m_preparingPending = false;
    if (m_sending.active && !m_sending.done && !m_sending.preparing) {
      // A transfer is already running; this read produced nothing to show.
      return;
    }
    m_closeTimer->stop();
    resetRow(m_sending);
    m_sending.active = true;
    m_sending.preparing = true;
    m_sending.box->show();
    m_sending.bar->setRange(0, 0);
    updateTitle(m_sending);
    showWindow();
    m_prepareTimeout->start(kPrepareTimeoutMs);
  });

  m_prepareTimeout->setSingleShot(true);
  connect(m_prepareTimeout, &QTimer::timeout, this, [this] { cancelPreparing(); });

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
  iconLabel->setPixmap(icon.pixmap(QSize(28, 28)));
  layout->addWidget(iconLabel, 0, Qt::AlignTop);

  auto *right = new QVBoxLayout;
  right->setSpacing(2);
  row.title = new QLabel(box);
  row.bar = new QProgressBar(box);
  row.bar->setTextVisible(false);
  row.bar->setRange(0, 100);
  row.bar->setFocusPolicy(Qt::NoFocus);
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

void ClipboardProgressDialog::placeInCorner()
{
  adjustSize();
  const QScreen *screen = QGuiApplication::screenAt(QCursor::pos());
  if (screen == nullptr) {
    screen = QGuiApplication::primaryScreen();
  }
  if (screen == nullptr) {
    return;
  }
  const QRect area = screen->availableGeometry();
  const QSize hint = sizeHint();
  move(
      area.x() + area.width() - hint.width() - kCornerMargin, area.y() + area.height() - hint.height() - kCornerMargin
  );
}

void ClipboardProgressDialog::keepInCorner()
{
  if (isHidden()) {
    return;
  }
  placeInCorner();
}

void ClipboardProgressDialog::showWindow()
{
  if (isHidden()) {
    placeInCorner();
    show();
  } else {
    keepInCorner();
  }
}

void ClipboardProgressDialog::showPreparing()
{
  // Reading and packing the files happens before the transfer starts. Only
  // show it when it takes a moment: a single small file packs instantly, and
  // a read that ends up sending nothing (an unchanged clipboard, a refused
  // one) is cancelled before this timer fires and leaves the window alone.
  m_preparingPending = true;
  m_prepareTimer->start(kPrepareDelayMs);
}

void ClipboardProgressDialog::cancelPreparing()
{
  m_preparingPending = false;
  m_prepareTimer->stop();
  m_prepareTimeout->stop();
  if (!m_sending.preparing) {
    return;
  }
  resetRow(m_sending);
  if (!m_sending.active && !m_receiving.active) {
    hide();
  }
}

void ClipboardProgressDialog::startTransfer(const QString &direction, qint64 total, const QString &peer)
{
  Row &row = rowFor(direction);
  if (total < kMinVisibleBytes) {
    // Not worth a window; a preparing state for this transfer is dropped too.
    if (row.preparing) {
      resetRow(row);
      if (!m_sending.active && !m_receiving.active) {
        hide();
      }
    }
    return;
  }

  m_preparingPending = false;
  m_prepareTimer->stop();
  m_prepareTimeout->stop();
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
    keepInCorner();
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
    m_prepareTimeout->stop();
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
