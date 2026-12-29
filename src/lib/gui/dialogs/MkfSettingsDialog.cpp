/*
 * MKF -- Mouse, Keyboard & Files
 * SPDX-License-Identifier: GPL-2.0-only WITH LicenseRef-OpenSSL-Exception
 */

#include "MkfSettingsDialog.h"

#include "MouseButtonsDialog.h"
#include "common/PlatformInfo.h"
#include "common/Settings.h"

#include <QCheckBox>
#include <QColorDialog>
#include <QDialogButtonBox>
#include <QFile>
#include <QGroupBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QVBoxLayout>

namespace {

QString trustedPhonesFile()
{
  return Settings::tlsDir() + QStringLiteral("/trusted-phones");
}

} // namespace

MkfSettingsDialog::MkfSettingsDialog(QWidget *parent) : QDialog(parent)
{
  setWindowTitle(QStringLiteral("Ajustes do MKF"));

  auto *layout = new QVBoxLayout(this);
  auto *intro = new QLabel(QStringLiteral("Estes ajustes valem para este computador e para os ligados a ele."), this);
  intro->setWordWrap(true);
  layout->addWidget(intro);

  const auto group = [this, layout](const QString &title) {
    auto *box = new QGroupBox(title, this);
    layout->addWidget(box);
    return new QVBoxLayout(box);
  };
  const auto toggle = [this](QVBoxLayout *into, const QString &key, const QString &text) {
    auto *box = new QCheckBox(text, this);
    box->setChecked(Settings::value(key).toBool());
    into->addWidget(box);
    m_toggles.append({key, box});
    return box;
  };

  auto *share = group(QStringLiteral("Copiar e colar entre computadores"));
  toggle(share, Settings::Mkf::Clipboard, QStringLiteral("Texto e imagens"));
  toggle(share, Settings::Mkf::FileCopy, QStringLiteral("Arquivos e pastas"));
  auto *note = new QLabel(QStringLiteral("Senhas copiadas de um gerenciador de senhas nunca são compartilhadas."), this);
  note->setWordWrap(true);
  note->setEnabled(false);
  share->addWidget(note);

  auto *phone = group(QStringLiteral("Celular"));
  auto *phones = toggle(phone, Settings::Mkf::Phones, QStringLiteral("Permitir o app MKF do celular"));
  auto *phoneClipboard = toggle(
      phone, Settings::Mkf::PhoneClipboard, QStringLiteral("Compartilhar o que for copiado com o celular")
  );
  auto *phonePower = toggle(
      phone, Settings::Mkf::PhonePower, QStringLiteral("Deixar o celular pôr o computador para dormir ou hibernar")
  );
  m_forget = new QPushButton(QStringLiteral("Esquecer os celulares pareados…"), this);
  m_forget->setEnabled(QFile::exists(trustedPhonesFile()));
  connect(m_forget, &QPushButton::clicked, this, &MkfSettingsDialog::forgetPhones);
  phone->addWidget(m_forget, 0, Qt::AlignLeft);
  const auto phoneOptions = [phones, phoneClipboard, phonePower] {
    phoneClipboard->setEnabled(phones->isChecked());
    phonePower->setEnabled(phones->isChecked());
  };
  connect(phones, &QCheckBox::toggled, this, phoneOptions);
  phoneOptions();

  auto *computers = group(QStringLiteral("Outros computadores"));
  toggle(computers, Settings::Mkf::MacMic, QStringLiteral("Usar o microfone do Mac neste computador"));
  toggle(
      computers, Settings::Mkf::KeepAwake,
      QStringLiteral("Manter a tela do outro ligada enquanto você usa um deles")
  );

  if (deskflow::platform::isWindows()) {
    toggle(
        computers, Settings::Mkf::MacSleepWithPc,
        QStringLiteral("O Mac dorme quando este PC desligar, reiniciar ou suspender")
    );
    toggle(
        computers, Settings::Mkf::MacLidAwake,
        QStringLiteral("Manter o Mac acordado com a tampa fechada, se estiver na tomada")
    );
    auto *lidNote = new QLabel(QStringLiteral("Na primeira vez, o Mac pede a senha dele numa janela."), this);
    lidNote->setEnabled(false);
    lidNote->setIndent(22);
    computers->addWidget(lidNote);
    toggle(
        computers, Settings::Mkf::MacAwayNotice,
        QStringLiteral("Avisar se o Mac responder na rede sem o MKF conectar (senha do FileVault)")
    );
  }

  auto *mouse = group(QStringLiteral("Mouse e cursor"));
  auto *trail = toggle(
      mouse, Settings::Mkf::CursorTrail, QStringLiteral("Mostrar um rastro ao girar o mouse, para achar o cursor")
  );
  auto *colorRow = new QHBoxLayout;
  colorRow->addSpacing(22);
  colorRow->addWidget(new QLabel(QStringLiteral("Cor do rastro:"), this));
  m_colorButton = new QPushButton(this);
  colorRow->addWidget(m_colorButton);
  auto *blue = new QPushButton(QStringLiteral("Azul do MKF"), this);
  colorRow->addWidget(blue);
  colorRow->addStretch();
  mouse->addLayout(colorRow);
  showColor(QColor(Settings::value(Settings::Mkf::CursorTrailColor).toString()));
  connect(m_colorButton, &QPushButton::clicked, this, [this] {
    const QColor chosen = QColorDialog::getColor(m_color, this, QStringLiteral("Cor do rastro"));
    if (chosen.isValid())
      showColor(chosen);
  });
  connect(blue, &QPushButton::clicked, this, [this] { showColor(QColor(Settings::kMkfBlue)); });
  const auto trailOptions = [this, trail, blue] {
    m_colorButton->setEnabled(trail->isChecked());
    blue->setEnabled(trail->isChecked());
  };
  connect(trail, &QCheckBox::toggled, this, trailOptions);
  trailOptions();

  toggle(mouse, Settings::Mkf::EscapeReturns, QStringLiteral("Segurar Esc por 5 segundos traz o cursor de volta"));
  if (deskflow::platform::isWindows()) {
    auto *buttons = new QPushButton(QStringLiteral("Botões do mouse…"), this);
    mouse->addWidget(buttons, 0, Qt::AlignLeft);
    connect(buttons, &QPushButton::clicked, this, [this] {
      MouseButtonsDialog dialog(this);
      if (dialog.exec() == QDialog::Accepted)
        m_buttonsChanged = true;
    });
  }

  auto *box = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
  box->button(QDialogButtonBox::Save)->setText(QStringLiteral("Salvar"));
  box->button(QDialogButtonBox::Cancel)->setText(QStringLiteral("Cancelar"));
  connect(box, &QDialogButtonBox::accepted, this, &MkfSettingsDialog::accept);
  connect(box, &QDialogButtonBox::rejected, this, &MkfSettingsDialog::reject);
  layout->addWidget(box);

  setMinimumWidth(480);
}

void MkfSettingsDialog::showColor(const QColor &color)
{
  m_color = color.isValid() ? color : QColor(Settings::kMkfBlue);
  QPixmap swatch(32, 16);
  swatch.fill(m_color);
  m_colorButton->setIcon(QIcon(swatch));
  m_colorButton->setIconSize(swatch.size());
  m_colorButton->setText(m_color.name().toUpper());
}

void MkfSettingsDialog::forgetPhones()
{
  const auto answer = QMessageBox::question(
      this, windowTitle(),
      QStringLiteral("Todos os celulares precisarão ser pareados de novo. Esquecer agora?")
  );
  if (answer != QMessageBox::Yes)
    return;
  if (QFile::remove(trustedPhonesFile())) {
    m_forget->setEnabled(false);
  } else {
    QMessageBox::warning(this, windowTitle(), QStringLiteral("Não consegui apagar a lista de celulares."));
  }
}

void MkfSettingsDialog::accept()
{
  for (const auto &toggle : std::as_const(m_toggles))
    Settings::setValue(toggle.key, toggle.box->isChecked());
  Settings::setValue(Settings::Mkf::CursorTrailColor, m_color.name());
  Settings::save();
  QDialog::accept();
}
