#include "settingdesc.h"
#include "components/scriptmanager/scriptmanager.h"
#include "settingsdialog.h"

#include <initializer_list>

#include <utility>
#include "ui_settingsdialog.h"

import impulse.runtime;
import impulse.preferences;
import impulse.theme;

// the about text's single home: the version line is dynamic, and a second
// copy living in the .ui would be the next change-one-miss-the-rest drift
static QString aboutHtml() {
    return QStringLiteral("<p><b>ImPulse %1</b></p>"
                          "<p>A fast and easy to use image viewer. Video support via libmpv.</p>"
                          "<p>ImPulse is a fork of qimgv: the backend now runs on a Rust engine "
                          "that owns the directory listing and the decode schedule — it decides "
                          "which decode runs next, while the C++ side submits the requests and "
                          "executes the work.</p>"
                          "<p><b>GitHub page:</b> "
                          "<a href=\"https://github.com/DropGuard/ImPulse\">"
                          "https://github.com/DropGuard/ImPulse</a></p>"
                          "<p><b>Based on qimgv</b> by "
                          "<a href=\"https://github.com/easymodo/qimgv\">easymodo</a> and "
                          "<a href=\"https://github.com/easymodo/qimgv/graphs/contributors\">"
                          "contributors</a> — the interface and the artwork come from there.</p>"
                          "<p>High-quality scaling uses "
                          "<a href=\"https://github.com/Cykooz/fast_image_resize\">fast_image_resize</a> "
                          "by Kirill Kuzminykh. Sharpening uses "
                          "<a href=\"https://github.com/awxkee/libblur\">libblur</a>.</p>"
                          "<p>ImPulse is licensed under the "
                          "<a href=\"https://www.gnu.org/licenses/gpl-3.0.en.html\">"
                          "GNU GPL Version 3</a>.</p>"
                          "<p>Report any issues / request features "
                          "<a href=\"https://github.com/DropGuard/ImPulse/issues\">here</a>.</p>")
        .arg(appVersion.toString());
}

SettingsDialog::SettingsDialog(QWidget *parent) : QDialog(parent), m_ui(new Ui::SettingsDialog) {
    m_ui->setupUi(this);
    m_checks = {
        {m_ui->loopSlideshowCheckBox, &Settings::loopSlideshow, &Settings::setLoopSlideshow},
        {m_ui->fullscreenCheckBox, &Settings::fullscreenMode, &Settings::setFullscreenMode},
        {m_ui->videoPlaybackCheckBox, &Settings::videoPlayback, &Settings::setVideoPlayback},
        {m_ui->playSoundsCheckBox, &Settings::playVideoSounds, &Settings::setPlayVideoSounds},
        {m_ui->enablePanelCheckBox, &Settings::panelEnabled, &Settings::setPanelEnabled},
        {m_ui->panelFullscreenOnlyCheckBox, &Settings::panelFullscreenOnly, &Settings::setPanelFullscreenOnly},
        {m_ui->squareThumbnailsCheckBox, &Settings::squareThumbnails, &Settings::setSquareThumbnails},
        {m_ui->transparencyGridCheckBox, &Settings::transparencyGrid, &Settings::setTransparencyGrid},
        {m_ui->showHiddenFilesCheckBox, &Settings::showHiddenFiles, &Settings::setShowHiddenFiles},
        {m_ui->enableSmoothScrollCheckBox, &Settings::enableSmoothScroll, &Settings::setEnableSmoothScroll},
        {m_ui->usePreloaderCheckBox, &Settings::usePreloader, &Settings::setUsePreloader},
        {m_ui->useThumbnailCacheCheckBox, &Settings::useThumbnailCache, &Settings::setUseThumbnailCache},
        {m_ui->smoothUpscalingCheckBox, &Settings::smoothUpscaling, &Settings::setSmoothUpscaling},
        {m_ui->expandImageCheckBox, &Settings::expandImage, &Settings::setExpandImage},
        {m_ui->smoothAnimatedImagesCheckBox, &Settings::smoothAnimatedImages, &Settings::setSmoothAnimatedImages},
        {m_ui->blurBackgroundCheckBox, &Settings::blurBackground, &Settings::setBlurBackground},
        {m_ui->confirmTrashCheckBox, &Settings::confirmTrash, &Settings::setConfirmTrash},
        {m_ui->unlockMinZoomCheckBox, &Settings::unlockMinZoom, &Settings::setUnlockMinZoom},
        {m_ui->trackpadDetectionCheckBox, &Settings::trackpadDetection, &Settings::setTrackpadDetection},
        {m_ui->clickableEdgesCheckBox, &Settings::clickableEdges, &Settings::setClickableEdges},
        {m_ui->clickableEdgesVisibleCheckBox, &Settings::clickableEdgesVisible, &Settings::setClickableEdgesVisible},
        {m_ui->showInfoBarFullscreen, &Settings::infoBarFullscreen, &Settings::setInfoBarFullscreen},
        {m_ui->showInfoBarWindowed, &Settings::infoBarWindowed, &Settings::setInfoBarWindowed},
        {m_ui->showExtendedInfoTitle, &Settings::windowTitleExtendedInfo, &Settings::setWindowTitleExtendedInfo},
        {m_ui->cursorAutohideCheckBox, &Settings::cursorAutohide, &Settings::setCursorAutohide},
        {m_ui->unloadThumbsCheckBox, &Settings::unloadThumbs, &Settings::setUnloadThumbs},
        {m_ui->animatedJxlCheckBox, &Settings::jxlAnimation, &Settings::setJxlAnimation},
        {m_ui->autoResizeWindowCheckBox, &Settings::autoResizeWindow, &Settings::setAutoResizeWindow},
        {m_ui->panelCenterSelectionCheckBox, &Settings::panelCenterSelection, &Settings::setPanelCenterSelection},
        {m_ui->useFixedZoomLevelsCheckBox, &Settings::useFixedZoomLevels, &Settings::setUseFixedZoomLevels},
        {m_ui->pinPanelCheckBox, &Settings::panelPinned, &Settings::setPanelPinned},
    };

    this->setWindowTitle(tr("Preferences — ") + qApp->applicationName());

    m_ui->shortcutsTableWidget->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
    connect(m_ui->shortcutFilter, &QLineEdit::textChanged, this, [this] {
        renderShortcuts();
    });
    m_ui->aboutAppTextBrowser->viewport()->setAutoFillBackground(false);
    m_ui->aboutAppTextBrowser->setHtml(aboutHtml());
    m_ui->versionLabel->setText("" + QApplication::applicationVersion());
    m_ui->qtVersionLabel->setText(qVersion());
    m_ui->appIconLabel->setPixmap(QIcon(":/res/icons/common/logo/app/22.png").pixmap(22, 22));
    m_ui->qtIconLabel->setPixmap(QIcon(":/res/icons/common/logo/3rdparty/qt22.png").pixmap(22, 16));

    auto *themes = m_ui->themeSelectorComboBox;
    themes->addItem(tr("Black"), COLORS_BLACK);
    themes->addItem(tr("Dark"), COLORS_DARK);
    themes->addItem(tr("Dark Blue"), COLORS_DARKBLUE);
    themes->addItem(tr("Light"), COLORS_LIGHT);
    themes->setPlaceholderText(tr("Custom"));
    connect(themes, &QComboBox::activated, this, [this, themes](int index) {
        setColorScheme(ThemeStore::colorScheme(static_cast<ColorSchemes>(themes->itemData(index).toInt())));
    });
    const auto colorButtons = m_ui->colorConfigSubgroup->findChildren<ColorSelectorButton *>();
    for(auto *button : colorButtons) {
        connect(button, &ColorSelectorButton::colorEdited, themes, [themes] {
            themes->setCurrentIndex(-1);
        });
    }
    connect(m_ui->modifySystemSchemeLabel, &ClickableLabel::clicked, this, [this] {
        m_ui->useSystemColorsCheckBox->setChecked(false);
        setColorScheme(ThemeStore::colorScheme(COLORS_CUSTOMIZED));
    });

    m_ui->colorSelectorIcons->setDescription(tr("Icons"));
    m_ui->colorSelectorAccent->setDescription(tr("Accent color"));
    m_ui->colorSelectorBackground->setDescription(tr("Windowed mode background"));
    m_ui->colorSelectorFullscreen->setDescription(tr("Fullscreen mode background"));
    m_ui->colorSelectorFolderview->setDescription(tr("FolderView background"));
    m_ui->colorSelectorFolderviewPanel->setDescription(tr("FolderView top panel"));
    m_ui->colorSelectorText->setDescription(tr("Text color"));
    m_ui->colorSelectorWidget->setDescription(tr("Widget background"));
    m_ui->colorSelectorWidgetBorder->setDescription(tr("Widget border"));
    m_ui->colorSelectorOverlay->setDescription(tr("Overlay background"));
    m_ui->colorSelectorOverlayText->setDescription(tr("Overlay text"));
    m_ui->colorSelectorScrollbar->setDescription(tr("Scrollbars"));

#ifndef USE_KDE_BLUR
    m_ui->blurBackgroundCheckBox->setEnabled(false);
#endif

#ifndef USE_MPV
    m_ui->videoPlaybackGroup->hide();
#endif

    // Initialize dependencies even when loading the default does not emit toggled().
    const auto showDetails = [](QCheckBox *option, std::initializer_list<QWidget *> details) {
        for(auto *detail : details) {
            detail->setVisible(option->isChecked());
            connect(option, &QCheckBox::toggled, detail, &QWidget::setVisible);
        }
    };
    showDetails(m_ui->enablePanelCheckBox, {m_ui->thumbnailPanelGroupContents});
    showDetails(m_ui->videoPlaybackCheckBox, {m_ui->videoPlaybackGroupContents});
    showDetails(m_ui->useFixedZoomLevelsCheckBox, {m_ui->fixedZoomControls});
    showDetails(m_ui->autoResizeWindowCheckBox,
                {m_ui->autoResizeLimitLabel, m_ui->autoResizeLimitSlider, m_ui->autoResizeLimit});
    showDetails(m_ui->expandImageCheckBox,
                {m_ui->expandLimitSlider, m_ui->expandImagesGroupContents, m_ui->expandLimitNote});
    showDetails(m_ui->clickableEdgesCheckBox, {m_ui->clickableEdgesVisibleCheckBox});
    showDetails(m_ui->useSystemColorsCheckBox, {m_ui->modifySystemSchemeLabel});
    connect(m_ui->useSystemColorsCheckBox, &QCheckBox::toggled, m_ui->colorsGroup, &QWidget::setHidden);
    connect(m_ui->useSystemColorsCheckBox, &QCheckBox::toggled, m_ui->themeSelectorComboBox, &QWidget::setHidden);
    connect(m_ui->useSystemColorsCheckBox, &QCheckBox::toggled, m_ui->loadPresetLabel, &QWidget::setHidden);
    connect(m_ui->quickCopyBrowseButton, &QPushButton::clicked, this, [this] {
        const auto folder =
            QFileDialog::getExistingDirectory(this, tr("Choose a quick copy folder"), m_ui->quickCopyLineEdit->text());
        if(!folder.isEmpty())
            m_ui->quickCopyLineEdit->setText(folder);
    });
    connect(m_ui->panelSizeSlider, &QSlider::valueChanged, this, &SettingsDialog::onPanelSizeChanged);

    auto *filters = m_ui->scalingQualityComboBox;
    filters->addItem(tr("Nearest neighbor (pixel art)"), QI_FILTER_NEAREST);
    filters->addItem(tr("Smooth (fast)"), QI_FILTER_BILINEAR);
    filters->addItem(tr("Smooth + sharpen"), QI_FILTER_BILINEAR_SHARPEN);
    filters->addItem(tr("High quality (Lanczos3 / Catmull-Rom)"), QI_FILTER_HIGH_QUALITY);
    filters->addItem(tr("High quality + sharpen"), QI_FILTER_HIGH_QUALITY_SHARPEN);

    if(!settings->supportedFormats().contains("jxl"))
        m_ui->animatedJxlCheckBox->hide();

    // setup radioBtn groups
    m_fitModeGrp.addButton(m_ui->fitModeWindow);
    m_fitModeGrp.addButton(m_ui->fitModeWidth);
    m_fitModeGrp.addButton(m_ui->fitMode1to1);
    m_folderEndGrp.addButton(m_ui->folderEndSwitchFolder);
    m_folderEndGrp.addButton(m_ui->folderEndNoAction);
    m_folderEndGrp.addButton(m_ui->folderEndLoop);
    m_zoomIndGrp.addButton(m_ui->zoomIndicatorAuto);
    m_zoomIndGrp.addButton(m_ui->zoomIndicatorOff);
    m_zoomIndGrp.addButton(m_ui->zoomIndicatorOn);

    auto *language = m_ui->langComboBox;
    language->addItem(tr("System language"), QStringLiteral("system"));
    language->addItem(QStringLiteral("Deutsch"), QStringLiteral("de_DE"));
    language->addItem(QStringLiteral("English"), QStringLiteral("en_US"));
    language->addItem(QStringLiteral("Español"), QStringLiteral("es_ES"));
    language->addItem(QStringLiteral("Français"), QStringLiteral("fr_FR"));
    language->addItem(QStringLiteral("日本語"), QStringLiteral("ja_JP"));
    language->addItem(QStringLiteral("Türkçe"), QStringLiteral("tr_TR"));
    language->addItem(QStringLiteral("Українська"), QStringLiteral("uk_UA"));
    language->addItem(QStringLiteral("简体中文"), QStringLiteral("zh_CN"));

    connect(this, &SettingsDialog::settingsChanged, settings, &Settings::sendChangeNotification);
    readSettings();

    adjustSizeToContents();
}
//------------------------------------------------------------------------------
SettingsDialog::~SettingsDialog() {
    delete m_ui;
}
//------------------------------------------------------------------------------
// an attempt to force minimum width to fit contents
void SettingsDialog::adjustSizeToContents() {
    for(auto *area : {m_ui->scrollArea, m_ui->scrollArea_3}) {
        area->widget()->layout()->activate();
        area->setMinimumWidth(area->widget()->minimumSizeHint().width());
    }
    setMinimumWidth(sizeHint().width() + 22);
}

void SettingsDialog::readSettings() {
    // checkbox bindings: one declaration, both directions
    for(const CheckBinding &b : std::as_const(m_checks))
        b.box->setChecked((settings->*b.get)());
    auto *language = m_ui->langComboBox;
    const int index = language->findData(settings->language());
    language->setCurrentIndex(index >= 0 ? index : language->findData(QString::fromUtf8(K_Language.defS)));
    m_ui->bgOpacitySlider->setValue(static_cast<int>(settings->backgroundOpacity() * 100));
    onBgOpacitySliderChanged(m_ui->bgOpacitySlider->value());
    m_ui->sortingComboBox->setCurrentIndex(settings->sortingMode());

    if(settings->zoomIndicatorMode() == INDICATOR_ENABLED)
        m_ui->zoomIndicatorOn->setChecked(true);
    else if(settings->zoomIndicatorMode() == INDICATOR_AUTO)
        m_ui->zoomIndicatorAuto->setChecked(true);
    else
        m_ui->zoomIndicatorOff->setChecked(true);
    if(settings->focusPointIn1to1Mode() == FOCUS_TOP)
        m_ui->focus1to1Top->setChecked(true);
    else if(settings->focusPointIn1to1Mode() == FOCUS_CENTER)
        m_ui->focus1to1Center->setChecked(true);
    else
        m_ui->focus1to1Cursor->setChecked(true);
    m_ui->slideshowIntervalSpinBox->setValue(settings->slideshowInterval());
    m_ui->imageScrollingComboBox->setCurrentIndex(settings->imageScrolling());
    if(settings->thumbPanelStyle() == TH_PANEL_SIMPLE)
        m_ui->thumbStyleSimple->setChecked(true);
    else
        m_ui->thumbStyleExtended->setChecked(true);
    m_ui->zoomLevels->setText(settings->zoomLevels());

    m_ui->startInFolderViewCheckBox->setChecked(settings->defaultViewMode() == MODE_FOLDERVIEW);

    if(settings->folderEndAction() == FOLDER_END_NO_ACTION)
        m_ui->folderEndNoAction->setChecked(true);
    else if(settings->folderEndAction() == FOLDER_END_LOOP)
        m_ui->folderEndLoop->setChecked(true);
    else
        m_ui->folderEndSwitchFolder->setChecked(true);

    // Automatic discovery must not turn into a fixed override on Apply.
    m_ui->mpvLineEdit->setText(settings->load<QString>(K_MpvBinary));
    m_ui->quickCopyLineEdit->setText(settings->load<QString>(K_QuickCopyDirectory));

    m_ui->zoomStepSlider->setValue(static_cast<int>(settings->zoomStep() * 100.f));
    onZoomStepSliderChanged(m_ui->zoomStepSlider->value());

    m_ui->mouseScrollingSpeedSlider->setValue(static_cast<int>((settings->mouseScrollingSpeed() - 0.5f) / 0.25f));
    onMouseScrollingSpeedSliderChanged(m_ui->mouseScrollingSpeedSlider->value());

    m_ui->autoResizeLimitSlider->setValue(static_cast<int>(settings->autoResizeLimit() / 5.f));
    onAutoResizeLimitSliderChanged(m_ui->autoResizeLimitSlider->value());

    m_ui->JPEGQualitySlider->setValue(settings->JPEGSaveQuality());
    onJPEGQualitySliderChanged(m_ui->JPEGQualitySlider->value());

    m_ui->expandLimitSlider->setValue(settings->expandLimit());
    onExpandLimitSliderChanged(m_ui->expandLimitSlider->value());

    m_ui->memoryLimitSpinBox->setValue(settings->memoryAllocationLimit());

    // ##### fit mode #####
    if(settings->imageFitMode() == FIT_WINDOW)
        m_ui->fitModeWindow->setChecked(true);
    else if(settings->imageFitMode() == FIT_WIDTH)
        m_ui->fitModeWidth->setChecked(true);
    else
        m_ui->fitMode1to1->setChecked(true);

    // ##### UI #####
    m_ui->scalingQualityComboBox->setCurrentIndex(m_ui->scalingQualityComboBox->findData(settings->scalingFilter()));
    m_ui->panelPositionComboBox->setCurrentIndex(settings->panelPosition());

    // reduce by 10x to have nice granular control in qslider
    m_ui->panelSizeSlider->setValue(settings->panelPreviewsSize() / 10);

    onPanelSizeChanged(m_ui->panelSizeSlider->value());

    m_ui->useSystemColorsCheckBox->setChecked(settings->useSystemColorScheme());
    setColorScheme(settings->colorScheme());
    m_shortcuts = actionManager->keymap();
    m_commands = scriptManager->allScripts();
    renderShortcuts();
}
//------------------------------------------------------------------------------
void SettingsDialog::saveSettings() {
    // background work is waited on where the new settings are consumed:
    // Core::readSettings() drains the shared worker pool before re-reading
    for(const CheckBinding &b : std::as_const(m_checks))
        (settings->*b.set)(b.box->isChecked());
    settings->setLanguage(m_ui->langComboBox->currentData().toString());

    if(m_ui->fitModeWindow->isChecked())
        settings->setImageFitMode(FIT_WINDOW);
    else if(m_ui->fitModeWidth->isChecked())
        settings->setImageFitMode(FIT_WIDTH);
    else
        settings->setImageFitMode(FIT_ORIGINAL);

    settings->setBackgroundOpacity(static_cast<qreal>(m_ui->bgOpacitySlider->value()) / 100.f);
    settings->setSortingMode(static_cast<SortingMode>(m_ui->sortingComboBox->currentIndex()));

    if(m_ui->zoomIndicatorOn->isChecked())
        settings->setZoomIndicatorMode(INDICATOR_ENABLED);
    else if(m_ui->zoomIndicatorAuto->isChecked())
        settings->setZoomIndicatorMode(INDICATOR_AUTO);
    else
        settings->setZoomIndicatorMode(INDICATOR_DISABLED);
    if(m_ui->focus1to1Top->isChecked())
        settings->setFocusPointIn1to1Mode(FOCUS_TOP);
    else if(m_ui->focus1to1Center->isChecked())
        settings->setFocusPointIn1to1Mode(FOCUS_CENTER);
    else
        settings->setFocusPointIn1to1Mode(FOCUS_CURSOR);

    settings->setSlideshowInterval(m_ui->slideshowIntervalSpinBox->value());

    if(m_ui->startInFolderViewCheckBox->isChecked())
        settings->setDefaultViewMode(MODE_FOLDERVIEW);
    else
        settings->setDefaultViewMode(MODE_DOCUMENT);

    if(m_ui->folderEndNoAction->isChecked())
        settings->setFolderEndAction(FOLDER_END_NO_ACTION);
    else if(m_ui->folderEndLoop->isChecked())
        settings->setFolderEndAction(FOLDER_END_LOOP);
    else
        settings->setFolderEndAction(FOLDER_END_GOTO_ADJACENT);

    settings->setMpvBinary(m_ui->mpvLineEdit->text());
    settings->setQuickCopyDirectory(m_ui->quickCopyLineEdit->text());
    settings->setScalingFilter(static_cast<ScalingFilter>(m_ui->scalingQualityComboBox->currentData().toInt()));
    settings->setImageScrolling(static_cast<ImageScrolling>(m_ui->imageScrollingComboBox->currentIndex()));
    if(m_ui->thumbStyleSimple->isChecked())
        settings->setThumbPanelStyle(TH_PANEL_SIMPLE);
    else
        settings->setThumbPanelStyle(TH_PANEL_EXTENDED);
    settings->setZoomLevels(m_ui->zoomLevels->text());

    int panelPos = m_ui->panelPositionComboBox->currentIndex();
    settings->setPanelPosition(static_cast<PanelPosition>(panelPos));

    settings->setPanelPreviewsSize(m_ui->panelSizeSlider->value() * 10);

    settings->setJPEGSaveQuality(m_ui->JPEGQualitySlider->value());
    settings->setZoomStep(static_cast<qreal>(m_ui->zoomStepSlider->value() / 100.f));
    settings->setMouseScrollingSpeed(static_cast<qreal>(0.5f + (m_ui->mouseScrollingSpeedSlider->value() * 0.25f)));
    settings->setAutoResizeLimit(m_ui->autoResizeLimitSlider->value() * 5);
    settings->setExpandLimit(m_ui->expandLimitSlider->value());
    settings->setMemoryAllocationLimit(m_ui->memoryLimitSpinBox->value());

    settings->setUseSystemColorScheme(m_ui->useSystemColorsCheckBox->isChecked());

    saveColorScheme();
    saveShortcuts();

    for(Scope scope : kAllScopes)
        actionManager->saveScope(scope);
    emit settingsChanged();
}
//------------------------------------------------------------------------------
void SettingsDialog::saveSettingsAndClose() {
    saveSettings();
    this->close();
}
//------------------------------------------------------------------------------
void SettingsDialog::resetZoomLevels() {
    m_ui->zoomLevels->setText(settings->defaultZoomLevels());
}
//------------------------------------------------------------------------------
void SettingsDialog::selectMpvPath() {
    const auto file =
        QFileDialog::getOpenFileName(this, tr("Navigate to mpv binary"), m_ui->mpvLineEdit->text(), "mpv*");
    if(!file.isEmpty())
        m_ui->mpvLineEdit->setText(file);
}

void SettingsDialog::onPanelSizeChanged(int value) {
    m_ui->panelSizeLabel->setText(tr("%1 px").arg(value * 10));
}

void SettingsDialog::onExpandLimitSliderChanged(int value) {
    if(value == 0)
        m_ui->expandLimitLabel->setText(tr("Maximum"));
    else
        m_ui->expandLimitLabel->setText(QString::number(value) + "x");
}
//------------------------------------------------------------------------------
void SettingsDialog::onJPEGQualitySliderChanged(int value) {
    m_ui->JPEGQualityLabel->setText(QString::number(value) + "%");
}
//------------------------------------------------------------------------------
void SettingsDialog::onZoomStepSliderChanged(int value) {
    m_ui->zoomStepLabel->setText(QString::number(value / 100.f, 'f', 2) + "x");
}
//------------------------------------------------------------------------------
void SettingsDialog::onMouseScrollingSpeedSliderChanged(int value) {
    m_ui->mouseScrollingSpeedLabel->setText(QString::number(0.5f + (value * 0.25f), 'f', 2) + "x");
}
//------------------------------------------------------------------------------
void SettingsDialog::onBgOpacitySliderChanged(int value) {
    m_ui->bgOpacityPercentLabel->setText(QString::number(value) + "%");
}
//------------------------------------------------------------------------------
void SettingsDialog::onAutoResizeLimitSliderChanged(int value) {
    m_ui->autoResizeLimit->setText(QString::number(value * 5.f, 'f', 0) + "%");
}
