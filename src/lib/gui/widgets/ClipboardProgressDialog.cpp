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

constexpr auto kFailedStyle = "color: #d9534f;";
constexpr auto kFailedBarStyle = "QProgressBar::chunk { background-color: #d9534f; }";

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

  m_cancelButton = new QToolButton(this);
  m_cancelButton->setAutoRaise(true);
  m_cancelButton->setFocusPolicy(Qt::NoFocus);
  m_cancelButton->setCursor(Qt::PointingHandCursor);
  m_cancelButton->setText(tr("Cancel"));
  m_cancelButton->setToolTip(tr("Stop the running file transfer"));
  m_cancelButton->hide();
  connect(m_cancelButton, &QToolButton::clicked, this, [this] {
    if (hasActiveRow()) {
      Q_EMIT cancelRequested();
    }
  });
  header->addWidget(m_cancelButton);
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
    if (m_sending.failed || m_receiving.failed) {
      // A failed row stays red until the user closes the window; only the
      // completed row beside it is dropped.
      if (m_sending.done) {
        resetRow(m_sending);
      }
      if (m_receiving.done) {
        resetRow(m_receiving);
      }
      updateCancelButton();
      return;
    }
    hide();
    resetRow(m_sending);
    resetRow(m_receiving);
    updateCancelButton();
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
  row.icon = iconLabel;
  row.baseIcon = icon;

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
  row.failed = false;
  row.total = 0;
  row.box->hide();
  row.bar->setStyleSheet(QString());
  row.bar->setRange(0, 100);
  row.bar->setValue(0);
  row.title->setStyleSheet(QString());
  row.status->setStyleSheet(QString());
  row.title->clear();
  row.status->clear();
  if (row.icon != nullptr) {
    row.icon->setPixmap(row.baseIcon.pixmap(QSize(28, 28)));
  }
}

bool ClipboardProgressDialog::hasActiveRow() const
{
  return m_sending.active || m_receiving.active || m_sending.preparing || m_receiving.preparing;
}

void ClipboardProgressDialog::updateCancelButton()
{
  if (m_cancelButton == nullptr) {
    return;
  }
  m_cancelButton->setVisible(hasActiveRow());
}

QString ClipboardProgressDialog::failureText(const QString &reason)
{
  if (reason == QStringLiteral("source_unavailable")) {
    return tr("Failed: the source file is no longer available");
  }
  if (reason == QStringLiteral("verify_failed")) {
    return tr("Failed: checksum mismatch");
  }
  if (reason == QStringLiteral("timeout")) {
    return tr("Failed: the transfer timed out");
  }
  if (reason == QStringLiteral("disconnected")) {
    return tr("Failed: the connection was lost");
  }
  if (reason == QStringLiteral("superseded")) {
    return tr("Cancelled: the clipboard changed");
  }
  if (reason == QStringLiteral("cancelled")) {
    return tr("Cancelled");
  }
  return tr("Failed");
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
    updateCancelButton();
    return;
  }
  resetRow(m_sending);
  if (!m_sending.active && !m_receiving.active) {
    hide();
  }
  updateCancelButton();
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
      updateCancelButton();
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
  updateCancelButton();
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
    updateCancelButton();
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
  updateCancelButton();
}

void ClipboardProgressDialog::failTransfer(const QString &direction, const QString &peer, const QString &reason)
{
  m_preparingPending = false;
  m_prepareTimer->stop();
  m_prepareTimeout->stop();
  m_closeTimer->stop();

  Row &row = rowFor(direction);
  if (isSending(direction)) {
    m_sendingPeer = peer;
  } else {
    m_receivingPeer = peer;
  }
  row.active = false;
  row.preparing = false;
  row.done = false;
  row.failed = true;
  row.box->show();
  updateTitle(row);
  row.bar->setRange(0, 100);
  row.bar->setValue(100);
  row.bar->setStyleSheet(QString::fromLatin1(kFailedBarStyle));
  row.status->setText(failureText(reason));
  row.status->setStyleSheet(QString::fromLatin1(kFailedStyle));
  row.title->setStyleSheet(QString::fromLatin1(kFailedStyle));
  if (row.icon != nullptr) {
    const auto errorIcon = QIcon::fromTheme(QStringLiteral("dialog-error"), row.baseIcon);
    row.icon->setPixmap(errorIcon.pixmap(QSize(28, 28)));
  }
  // Failures stay visible until the user closes the window.
  showWindow();
  updateCancelButton();
}

void ClipboardProgressDialog::cancelTransfer(const QString &direction)
{
  Row &row = rowFor(direction);
  if (!row.active && !row.preparing && !row.failed) {
    updateCancelButton();
    return;
  }
  resetRow(row);
  if (!m_sending.active && !m_receiving.active && !m_sending.done && !m_receiving.done && !m_receiving.failed) {
    hide();
  }
  updateCancelButton();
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
