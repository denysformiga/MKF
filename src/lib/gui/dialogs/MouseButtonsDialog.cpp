/*
 * MKF -- Mouse, Keyboard & Files
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "MouseButtonsDialog.h"

#include "common/MouseButtonActions.h"
#include "common/Settings.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QKeySequenceEdit>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace buttons = mkf::buttons;

namespace {

//! Shown in the list for "a shortcut of your own"
constexpr uint32_t kCustomItem = buttons::kCustom;

struct Choice
{
  uint32_t action;
  const char *name;
};

const Choice kChoices[] = {
    {buttons::Default, "Padrão do mouse"},
    {buttons::Copy, "Copiar"},
    {buttons::Paste, "Colar"},
    {buttons::Cut, "Recortar"},
    {buttons::Undo, "Desfazer"},
    {buttons::Redo, "Refazer"},
    {buttons::SelectAll, "Selecionar tudo"},
    {buttons::Enter, "Enter"},
    {buttons::Escape, "Esc"},
    {buttons::Delete, "Delete"},
    {buttons::Back, "Voltar"},
    {buttons::Forward, "Avançar"},
    {buttons::NewTab, "Nova aba"},
    {buttons::CloseTab, "Fechar aba"},
    {buttons::ReopenTab, "Reabrir aba fechada"},
    {buttons::ShowDesktop, "Mostrar a área de trabalho"},
    {buttons::TaskView, "Ver todas as janelas"},
    {buttons::Screenshot, "Capturar parte da tela"},
    {buttons::PlayPause, "Tocar / pausar"},
    {buttons::NextTrack, "Próxima faixa"},
    {buttons::PreviousTrack, "Faixa anterior"},
    {buttons::Mute, "Silenciar"},
    {buttons::VolumeUp, "Aumentar o volume"},
    {buttons::VolumeDown, "Diminuir o volume"},
    {buttons::Nothing, "Não fazer nada"},
    {kCustomItem, "Atalho personalizado…"},
};

// keys a custom shortcut can use besides characters and F1 to F12
const struct
{
  Qt::Key qt;
  KeyID key;
} kSpecialKeys[] = {
    {Qt::Key_Backspace, kKeyBackSpace},
    {Qt::Key_Tab, kKeyTab},
    {Qt::Key_Return, kKeyReturn},
    {Qt::Key_Enter, kKeyReturn},
    {Qt::Key_Escape, kKeyEscape},
    {Qt::Key_Delete, kKeyDelete},
    {Qt::Key_Insert, kKeyInsert},
    {Qt::Key_Home, kKeyHome},
    {Qt::Key_End, kKeyEnd},
    {Qt::Key_PageUp, kKeyPageUp},
    {Qt::Key_PageDown, kKeyPageDown},
    {Qt::Key_Left, kKeyLeft},
    {Qt::Key_Up, kKeyUp},
    {Qt::Key_Right, kKeyRight},
    {Qt::Key_Down, kKeyDown},
    {Qt::Key_Print, kKeyPrint},
};

//! The key id of a Qt key, 0 if a shortcut can't use it
KeyID keyIdOf(Qt::Key key)
{
  if (key >= Qt::Key_F1 && key <= Qt::Key_F12)
    return kKeyF1 + (key - Qt::Key_F1);
  for (const auto &special : kSpecialKeys) {
    if (special.qt == key)
      return special.key;
  }
  if (key >= 0x20 && key < 0x100)
    return QChar(static_cast<char16_t>(key)).toLower().unicode();
  return 0;
}

Qt::Key qtKeyOf(KeyID key)
{
  if (key >= kKeyF1 && key <= kKeyF12)
    return static_cast<Qt::Key>(Qt::Key_F1 + (key - kKeyF1));
  for (const auto &special : kSpecialKeys) {
    if (special.key == key)
      return special.qt;
  }
  return static_cast<Qt::Key>(QChar(static_cast<char16_t>(key)).toUpper().unicode());
}

#ifdef Q_OS_WIN
// The core keeps remapped buttons away from applications. This hook is set up
// later, so it sees them first while the dialog is open.
MouseButtonsDialog *s_dialog = nullptr;
HHOOK s_hook = nullptr;

LRESULT CALLBACK identifyHook(int code, WPARAM wParam, LPARAM lParam)
{
  if (code == HC_ACTION && s_dialog != nullptr) {
    const auto *info = reinterpret_cast<const MSLLHOOKSTRUCT *>(lParam);
    int button = 0;
    bool down = false;
    switch (wParam) {
    case WM_LBUTTONDOWN:
      button = kButtonLeft;
      down = true;
      break;
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
      button = kButtonMiddle;
      down = wParam == WM_MBUTTONDOWN;
      break;
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
      button = kButtonRight;
      down = wParam == WM_RBUTTONDOWN;
      break;
    case WM_XBUTTONDOWN:
    case WM_XBUTTONUP:
      button = HIWORD(info->mouseData) == XBUTTON1 ? kButtonExtra0 : kButtonExtra1;
      down = wParam == WM_XBUTTONDOWN;
      break;
    }

    // only over the dialog, so the mouse keeps working everywhere else
    const HWND window = reinterpret_cast<HWND>(s_dialog->winId());
    if (button != 0 && GetForegroundWindow() == window &&
        GetAncestor(WindowFromPoint(info->pt), GA_ROOT) == window) {
      if (down)
        QMetaObject::invokeMethod(s_dialog, [button] {
          if (s_dialog != nullptr)
            s_dialog->showPressed(button);
        }, Qt::QueuedConnection);
      if (button != kButtonLeft)
        return 1;
    }
  }
  return CallNextHookEx(s_hook, code, wParam, lParam);
}
#endif

} // namespace

MouseButtonsDialog::MouseButtonsDialog(QWidget *parent) : QDialog(parent)
{
  setWindowTitle(QStringLiteral("Botões do mouse"));

  auto *layout = new QVBoxLayout(this);
  auto *intro = new QLabel(
      QStringLiteral(
          "Escolha o que cada botão faz. Vale para este computador e para os outros, "
          "usando o mouse deste. No Mac, Ctrl vira Command."
      ),
      this
  );
  intro->setWordWrap(true);
  layout->addWidget(intro);

  auto *grid = new QGridLayout;
  grid->setColumnStretch(1, 1);
  layout->addLayout(grid);

  // the order people look for them in: side buttons first
  const struct
  {
    ButtonID button;
    const char *name;
  } order[] = {
      {kButtonExtra0, "Lateral de voltar"},
      {kButtonExtra1, "Lateral de avançar"},
      {kButtonMiddle, "Clique da rodinha"},
      {kButtonRight, "Botão direito"},
  };

  int line = 0;
  for (const auto &entry : order) {
    Row &row = m_rows[entry.button - buttons::kFirstButton];
    row.name = new QLabel(QString::fromUtf8(entry.name), this);
    row.action = new QComboBox(this);
    for (const auto &choice : kChoices)
      row.action->addItem(QString::fromUtf8(choice.name), choice.action);
    row.name->setBuddy(row.action);

    row.customRow = new QWidget(this);
    auto *custom = new QHBoxLayout(row.customRow);
    custom->setContentsMargins(0, 0, 0, 0);
    row.keys = new QKeySequenceEdit(row.customRow);
    row.keys->setMaximumSequenceLength(1);
    row.win = new QCheckBox(QStringLiteral("com a tecla Windows"), row.customRow);
    custom->addWidget(row.keys, 1);
    custom->addWidget(row.win);

    grid->addWidget(row.name, line, 0);
    grid->addWidget(row.action, line, 1);
    grid->addWidget(row.customRow, line + 1, 1);
    line += 2;

    connect(row.action, &QComboBox::currentIndexChanged, this, [this, button = entry.button] {
      const Row &changed = m_rows[button - buttons::kFirstButton];
      changed.customRow->setVisible(changed.action->currentData().toUInt() == kCustomItem);
      adjustSize();
    });

    // show what is set now
    const uint32_t action = buttons::configured(entry.button);
    if ((action & buttons::kCustom) != 0) {
      const uint32_t mods = (action >> 24) & 0xfu;
      Qt::KeyboardModifiers qtMods;
      if (mods & buttons::kCtrl)
        qtMods |= Qt::ControlModifier;
      if (mods & buttons::kShift)
        qtMods |= Qt::ShiftModifier;
      if (mods & buttons::kAlt)
        qtMods |= Qt::AltModifier;
      row.keys->setKeySequence(QKeySequence(QKeyCombination(qtMods, qtKeyOf(action & 0xffffffu))));
      row.win->setChecked((mods & buttons::kWin) != 0);
      row.action->setCurrentIndex(row.action->findData(kCustomItem));
    } else {
      row.action->setCurrentIndex(qMax(0, row.action->findData(action)));
    }
    row.customRow->setVisible(row.action->currentData().toUInt() == kCustomItem);
  }

  m_pressed = new QLabel(
      QStringLiteral("Não sabe qual é qual? Aperte um botão do mouse em cima desta janela."), this
  );
  m_pressed->setWordWrap(true);
  layout->addWidget(m_pressed);

  auto *box = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
  box->button(QDialogButtonBox::Save)->setText(QStringLiteral("Salvar"));
  box->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("Cancelar"));
  connect(box, &QDialogButtonBox::accepted, this, &MouseButtonsDialog::accept);
  connect(box, &QDialogButtonBox::rejected, this, &MouseButtonsDialog::reject);
  layout->addWidget(box);

  setMinimumWidth(460);

#ifdef Q_OS_WIN
  s_dialog = this;
  s_hook = SetWindowsHookExW(WH_MOUSE_LL, identifyHook, GetModuleHandleW(nullptr), 0);
#endif
}

MouseButtonsDialog::~MouseButtonsDialog()
{
#ifdef Q_OS_WIN
  if (s_hook != nullptr)
    UnhookWindowsHookEx(s_hook);
  s_hook = nullptr;
  s_dialog = nullptr;
#endif
}

void MouseButtonsDialog::showPressed(int button)
{
  if (button == kButtonLeft) {
    return;
  }
  for (size_t i = 0; i < m_rows.size(); ++i) {
    const bool pressed = static_cast<int>(i) + buttons::kFirstButton == button;
    QFont font = m_rows[i].name->font();
    font.setBold(pressed);
    m_rows[i].name->setFont(font);
    if (pressed) {
      m_pressed->setText(QStringLiteral("Você apertou: %1.").arg(m_rows[i].name->text()));
      m_rows[i].action->setFocus();
    }
  }
}

void MouseButtonsDialog::accept()
{
  std::array<uint32_t, 4> actions{};
  for (size_t i = 0; i < m_rows.size(); ++i) {
    const Row &row = m_rows[i];
    uint32_t action = row.action->currentData().toUInt();
    if (action == kCustomItem) {
      const QKeySequence sequence = row.keys->keySequence();
      const KeyID key = sequence.isEmpty() ? 0 : keyIdOf(sequence[0].key());
      if (key == 0) {
        QMessageBox::warning(
            this, windowTitle(),
            QStringLiteral("Clique no campo ao lado de \"%1\" e aperte o atalho que você quer.").arg(row.name->text())
        );
        return;
      }
      const auto qtMods = sequence[0].keyboardModifiers();
      uint32_t mods = row.win->isChecked() || (qtMods & Qt::MetaModifier) ? buttons::kWin : 0;
      if (qtMods & Qt::ControlModifier)
        mods |= buttons::kCtrl;
      if (qtMods & Qt::ShiftModifier)
        mods |= buttons::kShift;
      if (qtMods & Qt::AltModifier)
        mods |= buttons::kAlt;
      action = buttons::custom(mods, key);
    }
    actions[i] = action;
  }

  for (size_t i = 0; i < actions.size(); ++i) {
    const auto button = static_cast<ButtonID>(buttons::kFirstButton + i);
    Settings::setValue(buttons::settingKey(button), actions[i]);
  }
  Settings::save();
  QDialog::accept();
}
