#include "filereplacedialog.h"
#include "ui_filereplacedialog.h"
#include <QDir>

namespace {
bool safeBasename(const QString &name) {
    return !name.isEmpty() && name != QLatin1String(".") && name != QLatin1String("..") &&
           !name.contains(QLatin1Char('/')) && !name.contains(QLatin1Char('\\')) && !name.contains(QLatin1Char(':')) &&
           !name.contains(QChar::Null) && !QDir::isAbsolutePath(name);
}
} // namespace

FileReplaceDialog::FileReplaceDialog(QWidget *parent) : QDialog(parent), m_ui(new Ui::FileReplaceDialog) {
    m_ui->setupUi(this);
    m_ui->srcLabel->setTextFormat(Qt::PlainText);
    m_ui->dstLabel->setTextFormat(Qt::PlainText);
    connect(m_ui->yesButton, &QPushButton::clicked, this, &FileReplaceDialog::onYesClicked);
    connect(m_ui->noButton, &QPushButton::clicked, this, &FileReplaceDialog::onNoClicked);
    connect(m_ui->cancelButton, &QPushButton::clicked, this, &FileReplaceDialog::onCancelClicked);
    connect(m_ui->renameButton, &QPushButton::clicked, this, &FileReplaceDialog::onRenameClicked);
    connect(m_ui->renameEdit, &QLineEdit::textChanged, this, &FileReplaceDialog::updateRenameButton);
    setMulti(false);
    setAllowRename(false);
    setMode(FILE_TO_FILE);
}

FileReplaceDialog::~FileReplaceDialog() {
    delete m_ui;
}

void FileReplaceDialog::setSource(const QString &src) {
    m_ui->srcLabel->setText(src);
}

void FileReplaceDialog::setDestination(const QString &dst) {
    m_ui->dstLabel->setText(dst);
}

void FileReplaceDialog::setMode(FileReplaceMode mode) {
    m_mode = mode;
    m_ui->yesButton->setEnabled(mode != FILE_TO_DIR);
    m_ui->yesButton->setText(mode == DIR_TO_DIR ? tr("Merge") : tr("Overwrite"));
    m_ui->noButton->setText(tr("Skip"));
    if(mode == FILE_TO_FILE) {
        setWindowTitle(tr("File already exists"));
        m_ui->titleLabel->setText(tr("Replace destination file?"));
        m_ui->applyAllCheckBox->setText(tr("Apply Overwrite or Skip to all file → file conflicts"));
    } else if(mode == DIR_TO_DIR) {
        setWindowTitle(tr("Directory already exists"));
        m_ui->titleLabel->setText(tr("Merge directories?"));
        m_ui->applyAllCheckBox->setText(tr("Apply Merge or Skip to all directory → directory conflicts"));
    } else if(mode == DIR_TO_FILE) {
        setWindowTitle(tr("Destination already exists"));
        m_ui->titleLabel->setText(tr("There is a file with that name. Replace it with the directory?"));
        m_ui->applyAllCheckBox->setText(tr("Apply Overwrite or Skip to all directory → file conflicts"));
    } else { // FILE_TO_DIR
        setWindowTitle(tr("Destination already exists"));
        m_ui->titleLabel->setText(tr("There is a directory with that name. Rename the file or skip it."));
        m_ui->applyAllCheckBox->setText(tr("Apply Skip to all file → directory conflicts"));
    }
}

void FileReplaceDialog::setMulti(bool multiple) {
    m_multi = multiple;
    m_ui->applyAllCheckBox->setVisible(m_multi);
}

void FileReplaceDialog::setAllowRename(bool allow) {
    m_allowRename = allow;
    m_ui->renameWidget->setVisible(allow);
    updateRenameButton();
}

const DialogResult &FileReplaceDialog::getResult() const {
    return m_result;
}

void FileReplaceDialog::onYesClicked() {
    if(m_mode == FILE_TO_DIR)
        return;
    m_result = {true, m_multi && m_ui->applyAllCheckBox->isChecked(), false};
    accept();
}

void FileReplaceDialog::onNoClicked() {
    m_result = {false, m_multi && m_ui->applyAllCheckBox->isChecked(), false};
    accept();
}

void FileReplaceDialog::onCancelClicked() {
    reject();
}

void FileReplaceDialog::reject() {
    m_result = {false, false, true};
    QDialog::reject();
}

void FileReplaceDialog::onRenameClicked() {
    const QString name = m_ui->renameEdit->text();
    if(!m_allowRename || !safeBasename(name))
        return;
    m_result = {false, false, false, name};
    accept();
}

void FileReplaceDialog::updateRenameButton() {
    m_ui->renameButton->setEnabled(m_allowRename && safeBasename(m_ui->renameEdit->text()));
}
