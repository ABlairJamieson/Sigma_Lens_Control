#include "../include/MainWindow.h"
#include "ui_MainWindow.h"

#include "../include/DevicePanel.h"

#include <QMessageBox>
#include <QFrame>
#include <QPixmap>
#include <QPainter>
#include <QImageReader>
#include <QFutureWatcher>
#include <QtConcurrent>
#include "TiffWriter.h"
#include <QScrollBar>
#include <QScrollArea>
#include <QFileInfo>
#include <QMouseEvent>
#include <QWheelEvent>
#include <cmath>
#include <QFileInfo>
#include <QDateTime>
#include <QDir>
#include "EnvironmentHistory.h"
#include "SensorLog.h"
#include "LiveViewClient.h"
#include <QCheckBox>
#include <QApplication>
#include <QPushButton>
#include <QDialog>
#include <QLabel>
#include <QComboBox>
#include <QScreen>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QKeyEvent>
#include <QCloseEvent>
#include <QSpinBox>
#include <QDoubleSpinBox>
#include <QTabBar>
#include <QSignalBlocker>
#include "AutofocusController.h"
#include <algorithm>
#include <QUuid>

// Small scoring boxes use exact sensor pixels; the wide box matches SDK alignment.
static QRect focusRectangle(const QPointF& centre, const QSize& sensor, int size=0) {
  if (size) {
    const int width=std::min(sensor.width(),size), height=std::min(sensor.height(),size);
    return QRect(int(std::clamp(centre.x()*sensor.width()-width/2.0,0.0,double(sensor.width()-width))),
                 int(std::clamp(centre.y()*sensor.height()-height/2.0,0.0,double(sensor.height()-height))),width,height);
  }
  const int width=std::min(sensor.width(),1024)/8*8, height=std::min(sensor.height(),768)/2*2;
  const int x=int(std::clamp(centre.x()*sensor.width()-width/2.0,0.0,double(sensor.width()-width)))/8*8;
  const int y=int(std::clamp(centre.y()*sensor.height()-height/2.0,0.0,double(sensor.height()-height)))/2*2;
  return QRect(x,y,width,height);
}

void MainWindow::openLogFile()
{
  QDir().mkpath("logs");

  const QString filename =
      QString("logs/session_%1.log")
      .arg(QDateTime::currentDateTime().toString("yyyyMMdd_hhmmss"));

  mLogFile.setFileName(filename);
  if (mLogFile.open(QIODevice::WriteOnly | QIODevice::Text)) {
    mLogStream.setDevice(&mLogFile);
    mLogStream << "Log started "
               << QDateTime::currentDateTime().toString(Qt::ISODate)
               << "\n";
    mLogStream.flush();
  }
}


void MainWindow::writeLogLine(const QString& line)
{
  if (!mLogFile.isOpen())
    return;

  mLogStream << QDateTime::currentDateTime().toString("HH:mm:ss.zzz")
             << " " << line << "\n";
  mLogStream.flush();
}

MainWindow::MainWindow(QWidget *parent)
  : QMainWindow(parent),
    ui(new Ui::MainWindow)
{
  ui->setupUi(this);

  // Keep the control pane width stable; give window growth to the preview.
  ui->splitter_main->setStretchFactor(0, 0);
  ui->splitter_main->setStretchFactor(1, 1);

  openLogFile();

  if (ui->actionAbout)
    connect(ui->actionAbout, &QAction::triggered, this, &MainWindow::showAbout);

  connect(ui->btn_applyCameraToAll, &QPushButton::clicked, this, &MainWindow::applyCameraToAll);
  connect(ui->btn_applyLensToAll,   &QPushButton::clicked, this, &MainWindow::applyLensToAll);
  connect(ui->btn_applyAllToAll,    &QPushButton::clicked, this, &MainWindow::applyAllToAll);
  connect(ui->btn_captureAll,       &QPushButton::clicked, this, &MainWindow::captureAll);

  if (ui->label_mainPreview)
  {
    ui->label_mainPreview->installEventFilter(this);
    ui->label_mainPreview->setCursor(Qt::CrossCursor);
    ui->label_mainPreview->setToolTip("Scroll to zoom at the cursor; middle-drag to pan. Click to place the selected sensor-pixel focus ROI. Right-click to centre the ROI. Fit resets zoom; Fullscreen enlarges the viewer.");
    ui->label_mainPreview->setScaledContents(false);
    ui->label_mainPreview->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Ignored);
  }


  if (ui->text_mainDebug) {
    ui->text_mainDebug->setReadOnly(true);
    ui->text_mainDebug->setMaximumHeight(110);
  }


  

  mEnvironmentHistory = new EnvironmentHistory(this);
  auto historyTab = [this](QWidget* content, const QString& title) {
    auto scroll = new QScrollArea(this); scroll->setWidgetResizable(true); scroll->setWidget(content);
    ui->tabWidget_devices->addTab(scroll,title);
  };
  historyTab(mEnvironmentHistory, "Environment history");
  historyTab(mEnvironmentHistory->createMotionTab(this), "Motion history");
  connect(mEnvironmentHistory, &EnvironmentHistory::loggingError, this, [this](const QString& message) { onPanelStatusMessage(0, message); });
  mLive = new LiveViewClient(this);
  mAutofocus = new AutofocusController(this);
  auto liveControls = new QHBoxLayout;
  mLiveToggle = new QCheckBox("Live view", this); mLiveToggle->setObjectName("check_liveView");
  mFullscreenButton = new QPushButton("Fullscreen", this); mFullscreenButton->setObjectName("btn_fullscreen");
  mZoomLabel = new QLabel("1.0×",this); mZoomLabel->setObjectName("previewZoom");
  mFitPreviewButton = new QPushButton("Fit",this); mFitPreviewButton->setObjectName("previewFit");
  mFitPreviewButton->setToolTip("Reset display zoom without moving the focus ROI; focus detail returns to 1:1");
  connect(mFitPreviewButton,&QPushButton::clicked,this,&MainWindow::fitPreview);
  liveControls->addWidget(mLiveToggle); liveControls->addStretch();
  liveControls->addWidget(mZoomLabel); liveControls->addWidget(mFitPreviewButton);
  liveControls->addWidget(mFullscreenButton);
  ui->verticalLayout_previewBox->insertLayout(0, liveControls);
  auto settingsRow = new QHBoxLayout;
  mFollowCapture = new QCheckBox("Use capture exposure/gain", this); mFollowCapture->setChecked(true);
  mFollowCapture->setObjectName("liveFollowCapture");
  mFollowCapture->setToolTip("Checked by default: live view follows capture exposure and gain. Live exposure is capped at 2 seconds. Uncheck to use separate preview settings.");
  mLiveExposure = new QDoubleSpinBox(this); mLiveExposure->setDecimals(3); mLiveExposure->setRange(0.001,2000); mLiveExposure->setSuffix(" ms");
  mLiveExposure->setObjectName("liveExposure"); mLiveExposure->setMaximumWidth(115);
  mLiveExposure->setToolTip("Live exposure is limited to 2 seconds. Capture exposure is unchanged.");
  mLiveGain = new QSpinBox(this); mLiveGain->setRange(0,1000); mLiveGain->setPrefix("Gain ");
  mLiveGain->setObjectName("liveGain"); mLiveGain->setMaximumWidth(110);
  settingsRow->addWidget(mFollowCapture); settingsRow->addWidget(mLiveExposure); settingsRow->addWidget(mLiveGain);
  ui->verticalLayout_previewBox->insertLayout(1, settingsRow);
  auto focusRow = new QHBoxLayout;
  // Autofocus requests its own sensor crop internally; manual zoom is independent.
  mFocusView = new QCheckBox("Focus detail",this); mFocusView->setObjectName("focusDetail");
  mFocusView->setToolTip("Show the selected unbinned crop. Scroll to magnify individual sensor pixels (up to 128×), middle-drag to pan, and Fit to return to 1:1. Fullscreen supports the same zoom. Select its location by clicking the full image; right-click to centre.");
  mFocusRadius = new QSpinBox(this); mFocusRadius->setRange(16,4545); mFocusRadius->setValue(256);
  mFocusRadius->setObjectName("autofocusRadius"); mFocusRadius->setMaximumWidth(110);
  mFocusRadius->setPrefix("± "); mFocusRadius->setSuffix(" raw");
  mFocusRadius->setToolTip("Autofocus search radius around current position; start near focus. Scores only the selected focus region.");
  mFocusSize = new QComboBox(this); mFocusSize->setObjectName("autofocusRegionSize");
  mFocusSize->addItem("AF: 1024 × 768 px",0);
  mFocusSize->addItem("AF: 100 × 100 px",100);
  mFocusSize->addItem("AF: 50 × 50 px",50);
  mFocusSize->setToolTip("Focus scoring area in original sensor pixels, independent of display zoom. Click the image to place it; use Focus detail (1:1) to select a small distant feature precisely.");
  mAutofocusButton = new QPushButton("Autofocus",this); mAutofocusButton->setObjectName("autofocusStart");
  mFineAutofocusButton = new QPushButton("Fine AF (average)",this);
  mFineAutofocusButton->setObjectName("autofocusFineStart");
  mFineAutofocusButton->setToolTip("Refine the current position: ±8 raw units in single-unit steps, using 8-frame averages of the selected 50×50 sensor pixels. Run normal autofocus first. For stationary targets.");
  mCancelFocus = new QPushButton("Cancel",this); mCancelFocus->setEnabled(false);
  mCancelFocus->setObjectName("autofocusCancel");
  focusRow->addWidget(mFocusView);
  focusRow->addWidget(mFocusSize);
  focusRow->addWidget(mFocusRadius);
  focusRow->addWidget(mAutofocusButton); focusRow->addWidget(mFineAutofocusButton); focusRow->addWidget(mCancelFocus);
  ui->verticalLayout_previewBox->insertLayout(2,focusRow);
  mLiveStatus = new QLabel("Live view idle — exposure limited to 2 s",this);
  mLiveStatus->setObjectName("liveStatus"); mLiveStatus->setWordWrap(true);
  mLiveStatus->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Maximum);
  mLiveStatus->setAlignment(Qt::AlignLeft | Qt::AlignTop);
  ui->verticalLayout_previewBox->insertWidget(3,mLiveStatus);
  ui->verticalLayout_previewBox->setStretchFactor(ui->label_mainPreview,1);
  connect(mFollowCapture,&QCheckBox::toggled,this,[this] { updateLiveSettings(); });
  connect(mLiveExposure,qOverload<double>(&QDoubleSpinBox::valueChanged),this,[this] { updateLiveSettings(); });
  connect(mLiveGain,qOverload<int>(&QSpinBox::valueChanged),this,[this] { updateLiveSettings(); });
  connect(mFocusView,&QCheckBox::toggled,mLive,&LiveViewClient::setFocusView);
  connect(mFocusSize,qOverload<int>(&QComboBox::currentIndexChanged),this,[this] {
    mFocusSizes[mPreviewSlot-1]=mFocusSize->currentData().toInt();
    mLive->setFocusSize(mFocusSizes[mPreviewSlot-1]);
    mFocusResult.clear(); renderPreview();
  });
  connect(mAutofocusButton,&QPushButton::clicked,this,[this] { mFineFocus=false; beginAutofocus(); });
  connect(mFineAutofocusButton,&QPushButton::clicked,this,&MainWindow::beginFineAutofocus);
  mFocusPrepareDeadline.setSingleShot(true);
  connect(&mFocusPrepareDeadline,&QTimer::timeout,this,[this] {
    finishAutofocus("No fresh focus-capable frame; update the host camera bridge or check the camera connection");
  });
  connect(mCancelFocus,&QPushButton::clicked,this,[this] {
    if (mFocusPreparing) finishAutofocus("Autofocus cancelled before lens movement");
    else mAutofocus->cancel();
  });
  connect(mAutofocus,&AutofocusController::moveRequested,this,[this](int position) {
    auto panel=panelBySlot1(mFocusSlot);
    if (!panel || !panel->requestFocus(position)) mAutofocus->cancel("Lens unavailable; focus position uncertain");
  });
  connect(mAutofocus,&AutofocusController::freshFrameRequested,mLive,&LiveViewClient::setFocusToken);
  connect(mAutofocus,&AutofocusController::progress,this,[this](const QString& message) {
    mLiveStatus->setText(message); onPanelStatusMessage(mFocusSlot,message);
  });
  connect(mAutofocus,&AutofocusController::finished,this,[this](bool, int, const QString& message) {
    finishAutofocus(message);
  });
  connect(mLive,&LiveViewClient::frameMetadata,this,[this](const QJsonObject& metadata) {
    const auto region=metadata.value("frame_region").toObject();
    const int w=region.value("sensor_width").toInt(), h=region.value("sensor_height").toInt();
    const QRect pixels(region.value("x").toInt(),region.value("y").toInt(),
                       region.value("width").toInt(),region.value("height").toInt());
    const bool valid=w>0 && h>0 && pixels.width()>0 && pixels.height()>0 &&
      pixels.x()>=0 && pixels.y()>=0 && pixels.x()+pixels.width()<=w && pixels.y()+pixels.height()<=h;
    if (valid) {
      mSensorSizes[mPreviewSlot-1]=QSize(w,h);
      mFrameRegions[mPreviewSlot-1]=QRectF(double(pixels.x())/w,double(pixels.y())/h,
                                        double(pixels.width())/w,double(pixels.height())/h);
    } else mFrameRegions[mPreviewSlot-1]=QRectF(0,0,1,1);
    mFrameIsDetail[mPreviewSlot-1]=metadata.value("view_mode").toString()=="focus" && valid;
    mFrameCoordinatesValid[mPreviewSlot-1]=valid || metadata.value("view_mode").toString()!="focus";
    renderPreview();
    if (mFocusPreparing) {
      if (!metadata.contains("focus_token") || !metadata.value("focus_score").isDouble() ||
          !metadata.value("focus_roi").isObject() || !valid) {
        finishAutofocus("Host bridge does not support autofocus; update it first"); return;
      }
      if (metadata.value("focus_token").toString()!=mFocusPrepareToken) return;
      const auto score=metadata.value("focus_roi").toObject();
      const QRect scored(score.value("x").toInt(),score.value("y").toInt(),
                         score.value("width").toInt(),score.value("height").toInt());
      if (mFineFocus && metadata.value("focus_average").toInt()!=8) {
        finishAutofocus("Host bridge does not support averaged fine autofocus; update it first"); return;
      }
      if (metadata.value("view_mode").toString()!="focus" || !pixels.contains(scored) ||
          scored != focusRectangle(mFocusCenters[mPreviewSlot-1],QSize(w,h),mFocusSizes[mPreviewSlot-1])) {
        finishAutofocus("Host bridge does not support autofocus; update it first"); return;
      }
      if (metadata.value("focus_score").toDouble()<=1 || metadata.value("mean_level").toDouble(-1)<5 ||
          metadata.value("mean_level").toDouble()>245 || metadata.value("saturated_fraction").toDouble(1)>.05) {
        finishAutofocus("Focus image is dark, saturated or has not enough detail; adjust exposure/subject and retry"); return;
      }
      mFocusPreparing=false; mFocusPrepareDeadline.stop();
      auto panel=panelBySlot1(mFocusSlot);
      if (!panel || !panel->focusReady()) { finishAutofocus("Lens status is not fresh; request lens status and retry"); return; }
      mAutofocus->start(panel->actualFocus(),mFocusRadius->value(),mFineFocus); return;
    }
    if (mAutofocus->active()) { mAutofocus->frameReceived(metadata); return; }
    mLiveStatus->setToolTip(QString("SDK frame read (including wait): %1 ms\nImage processing/JPEG: %2 ms\nRequest round trip: %3 ms\nJPEG payload: %4 bytes")
      .arg(metadata.value("acquisition_ms").toDouble(),0,'f',1)
      .arg(metadata.value("processing_ms").toDouble(),0,'f',1)
      .arg(metadata.value("round_trip_ms").toDouble(),0,'f',1)
      .arg(metadata.value("nbytes").toInt()));
    const double ms=metadata.value("frame_interval_ms").toDouble();
    mLiveStatus->setText((mFocusResult.isEmpty() ? QString() : mFocusResult+"\n")+QString("%1 fps | %2 ms / gain %3 | sensor %4×%5 | sharpness %6%7")
      .arg(ms>0 ? 1000.0/ms : 0,0,'f',1).arg(metadata.value("exposure_us").toInt()/1000.0,0,'f',3)
      .arg(metadata.value("gain").toInt()).arg(metadata.value("sensor_w").toInt())
      .arg(metadata.value("sensor_h").toInt()).arg(metadata.value("focus_score").toDouble(),0,'f',1)
      .arg(mFollowCapture->isChecked() && panelBySlot1(mPreviewSlot)->cameraSettings().exposureMs>2000 ? " | live capped at 2 s" : ""));
  });
  connect(mLiveToggle, &QCheckBox::toggled, this, [this](bool on) { if (on) startLive(); else { mLive->stop(); showLastCapture(); } });
  connect(mFullscreenButton, &QPushButton::clicked, this, &MainWindow::openFullscreen);
  connect(mLive, &LiveViewClient::frameReady, this, [this](const QImage& image) {
    mPreviewFrames[mPreviewSlot-1] = image; renderPreview();
  });
  connect(mLive, &LiveViewClient::recovering, this, [this](const QString& message) {
    mLiveStatus->setText(message); onPanelStatusMessage(mPreviewSlot,message);
  });
  connect(mLive, &LiveViewClient::failed, this, [this](const QString& message) {
    if (mAutofocus->active()) mAutofocus->cancel(message);
    else if (mFocusPreparing) finishAutofocus(message);
    mLiveToggle->setChecked(false);
    mLiveStatus->setText((mFocusResult.isEmpty() ? QString() : mFocusResult+"\n")+message);
    onPanelStatusMessage(mPreviewSlot, message);
  });
  connect(ui->tabWidget_devices, &QTabWidget::currentChanged, this, [this](int index) {
    if ((mAutofocus->active() || mFocusPreparing) && index+1 != mFocusSlot) {
      QSignalBlocker blocker(ui->tabWidget_devices); ui->tabWidget_devices->setCurrentIndex(mFocusSlot-1); return;
    }
    if (index < 0 || index >= 8 || index+1 == mPreviewSlot) return;
    mPreviewPanning=false; ui->label_mainPreview->setCursor(Qt::CrossCursor);
    if(mFullscreenLabel) mFullscreenLabel->setCursor(Qt::CrossCursor);
    mFocusResult.clear(); mLive->stop(); mPreviewSlot = index+1; updateLiveSettings(); if (!mLiveToggle->isChecked()) showLastCapture(); renderPreview(); updatePreviewControls();
    if (mLiveToggle->isChecked()) startLive();
  });
  initPanels();
  QSettings settings("HyperK","SigmaControl");
  for (int slot=1;slot<=8;++slot) {
    const auto path=settings.value(QString("pch%1/lastCaptureTiff").arg(slot)).toString();
    if (QFileInfo::exists(path)) mCapturedTiffPaths[slot-1]=path;
  }
  showLastCapture();
  updateLiveSettings();
  updateCaptureAllEnabled(); updatePreviewControls();
}

MainWindow::~MainWindow()
{
  if (mLive) mLive->stop();
  delete ui;
}

void MainWindow::showAbout()
{
  QMessageBox::about(this, "About",
    "Sigma Lens Control (multi-slot)\n"
    "Qt frontend for controlling Sigma lens (Teensy) and ASI camera via BeagleY bridge.\n");
}

void MainWindow::initPanels()
{
  mPanels.clear();
  mPanels.reserve(8);

  DevicePanel* panels[8] = {
    ui->devicePanel1, ui->devicePanel2, ui->devicePanel3, ui->devicePanel4,
    ui->devicePanel5, ui->devicePanel6, ui->devicePanel7, ui->devicePanel8
  };

  for (int i = 0; i < 8; ++i)
  {
    DevicePanel* p = panels[i];
    if (!p) continue;
    p->setSlotIndex(i + 1);
    mPanels.push_back(p);

    connect(p,&DevicePanel::cameraSettingsChanged,this,[this,p] {
      if (p->slotIndex()==mPreviewSlot && !mAutofocus->active() && !mFocusPreparing) updateLiveSettings();
    });
    connect(p,&DevicePanel::focusPositionReceived,this,[this,p](int position) {
      if (p->slotIndex()==mFocusSlot) mAutofocus->positionReceived(position);
    });
    connect(p, &DevicePanel::cameraCaptureBusy, this, [this](int slot, bool busy) {
      if (slot != mPreviewSlot) return;
      if (busy) mLive->stop();
      else if (mLiveToggle->isChecked()) startLive();
    });
    connect(p, &DevicePanel::cameraDiagnostics, mEnvironmentHistory->log(), &SensorLog::recordCameraDiagnostics);
    connect(p, &DevicePanel::environmentReading, mEnvironmentHistory, &EnvironmentHistory::record);
    connect(p, &DevicePanel::lensLedStateChanged,   this, &MainWindow::onLensLedChanged);
    connect(p, &DevicePanel::cameraLedStateChanged, this, &MainWindow::onCameraLedChanged);
    connect(p, &DevicePanel::statusMessage,         this, &MainWindow::onPanelStatusMessage);
    connect(p, &DevicePanel::captureSaved,          this, &MainWindow::onPanelCaptureSaved);
    connect(p, &DevicePanel::previewSaved, this, &MainWindow::onPanelPreviewSaved);
  }
}

DevicePanel* MainWindow::panelAtTab(int tabIndex) const
{
  if (!ui->tabWidget_devices) return nullptr;
  QWidget* w = ui->tabWidget_devices->widget(tabIndex);
  if (!w) return nullptr;
  auto p = w->findChild<DevicePanel*>();
  return p;
}

DevicePanel* MainWindow::panelBySlot1(int slot1) const
{
  const int idx = slot1 - 1;
  if (idx < 0 || idx >= mPanels.size()) return nullptr;
  return mPanels[idx];
}

void MainWindow::setLed(QWidget* w, DevicePanel::LedState st)
{
  if (!w) return;

  QString color = "#000";
  if (st == DevicePanel::LedState::Ready) color = "#0c0";
  else if (st == DevicePanel::LedState::NotReady) color = "#c00";

  w->setStyleSheet(QString(
    "min-width:14px; max-width:14px;"
    "min-height:14px; max-height:14px;"
    "border-radius:7px; border:1px solid #444;"
    "background:%1;").arg(color));
}
void MainWindow::startLive() {
  auto panel = panelBySlot1(mPreviewSlot);
  if (!panel || !panel->cameraConnected()) { mLiveToggle->setChecked(false); return; }
  if (panel->cameraBusy()) return;
  updateLiveSettings();
  mLive->start(panel->connectedCameraEndpoint(), qRound(mLiveExposure->value()*1000), mLiveGain->value());
}
void MainWindow::updateLiveSettings() {
  if (!mLiveExposure) return;
  const bool follow=mFollowCapture->isChecked();
  if (follow) {
    if (auto panel=panelBySlot1(mPreviewSlot)) {
      QSignalBlocker exposureBlock(mLiveExposure), gainBlock(mLiveGain);
      const auto settings=panel->cameraSettings();
      mLiveExposure->setValue(std::clamp(settings.exposureMs,0.001,2000.0));
      mLiveGain->setValue(settings.gain);
    }
  }
  mLiveExposure->setVisible(!follow); mLiveGain->setVisible(!follow);
  mLiveExposure->setEnabled(!follow && !mAutofocus->active() && !mFocusPreparing);
  mLiveGain->setEnabled(!follow && !mAutofocus->active() && !mFocusPreparing);
  mLive->setSettings(qRound(mLiveExposure->value()*1000),mLiveGain->value());
  mLive->setFocusCenter(mFocusCenters[mPreviewSlot-1]);
  { QSignalBlocker blocker(mFocusSize); mFocusSize->setCurrentIndex(mFocusSize->findData(mFocusSizes[mPreviewSlot-1])); }
  mLive->setFocusSize(mFocusSizes[mPreviewSlot-1]);
}
void MainWindow::beginFineAutofocus() {
  const auto panel=panelBySlot1(mPreviewSlot);
  if (!panel || !panel->focusReady() || !panel->cameraConnected() || panel->cameraBusy()) {
    mLiveStatus->setText("Fine autofocus needs a ready lens and connected camera."); return;
  }
  mFocusSize->setCurrentIndex(mFocusSize->findData(50));
  mFineFocus=true;
  beginAutofocus();
}
void MainWindow::beginAutofocus() {
  auto panel=panelBySlot1(mPreviewSlot);
  if (!panel || !panel->focusReady() || !panel->cameraConnected() || panel->cameraBusy()) {
    mLiveStatus->setText("Autofocus needs a ready lens and connected camera; request fresh lens status first."); return;
  }
  mFocusResult.clear();
  onPanelStatusMessage(mPreviewSlot,QString("Autofocus requested: starting raw %1, search ±%2; scoring %3; checking fresh ROI frames")
    .arg(panel->actualFocus()).arg(mFineFocus ? 8 : mFocusRadius->value()).arg(mFocusSize->currentText()));
  mFocusSlot=mPreviewSlot;
  mLive->setFocusAverage(mFineFocus ? 8 : 1);
  mFocusView->setChecked(true);
  if (!mLiveToggle->isChecked()) mLiveToggle->setChecked(true);
  panel->setAutofocusActive(true);
  ui->group_global->setEnabled(false);
  ui->tabWidget_devices->tabBar()->setEnabled(false);
  mAutofocusButton->setEnabled(false); mFineAutofocusButton->setEnabled(false); mCancelFocus->setEnabled(true);
  mFocusView->setEnabled(false); mFocusRadius->setEnabled(false); mFocusSize->setEnabled(false);
  mLiveToggle->setEnabled(false); mFollowCapture->setEnabled(false);
  mLiveExposure->setEnabled(false); mLiveGain->setEnabled(false);
  mFocusPreparing=true;
  mFocusPrepareToken="preflight-"+QUuid::createUuid().toString(QUuid::WithoutBraces);
  mLive->setFocusToken(mFocusPrepareToken); mFocusPrepareDeadline.start(30000);
  mLiveStatus->setText(mFineFocus ? "Fine autofocus: checking 8-frame averaged 50×50 region before lens movement" :
    "Autofocus: checking fresh focus-detail frames before lens movement");
  updateCaptureAllEnabled();
}
void MainWindow::finishAutofocus(const QString& message) {
  mFocusPreparing=false; mFocusPrepareDeadline.stop();
  ui->group_global->setEnabled(true);
  if (auto panel=panelBySlot1(mFocusSlot)) panel->setAutofocusActive(false);
  ui->tabWidget_devices->tabBar()->setEnabled(true);
  mLive->setFocusToken(QString()); mLive->setFocusAverage(1);
  mCancelFocus->setEnabled(false); mFocusView->setEnabled(true); mFocusRadius->setEnabled(true); mFocusSize->setEnabled(true);
  mFollowCapture->setEnabled(true);
  mFocusResult=message;
  mLiveStatus->setText(message); onPanelStatusMessage(mFocusSlot,message);
  updateLiveSettings(); updatePreviewControls(); updateCaptureAllEnabled(); renderPreview();
  if (mCloseAfterFocus) { mCloseAfterFocus=false; QTimer::singleShot(0,this,&QWidget::close); }
}
void MainWindow::closeEvent(QCloseEvent* event) {
  if (mAutofocus->active() || mFocusPreparing) {
    event->ignore(); mCloseAfterFocus=true;
    if (mFocusPreparing) finishAutofocus("Autofocus cancelled before lens movement");
    else mAutofocus->cancel("Window closing: returning to original focus");
    return;
  }
  QMainWindow::closeEvent(event);
}
void MainWindow::updatePreviewControls() {
  auto panel = panelBySlot1(mPreviewSlot);
  const bool connected = panel && panel->cameraConnected();
  mLiveToggle->setEnabled(connected && !mAutofocus->active() && !mFocusPreparing);
  mFineAutofocusButton->setEnabled(connected && !mAutofocus->active() && !mFocusPreparing && !panel->cameraBusy());
  mAutofocusButton->setEnabled(connected && !mAutofocus->active() && !mFocusPreparing && !panel->cameraBusy());
  if (!connected && mAutofocus->active()) mAutofocus->cancel("Camera disconnected");
  if (!connected) mLiveToggle->setChecked(false);
}
void MainWindow::renderPreview() {
  const auto& image = displayedImage();
  const double detailZoom=1.0/mDetailZoomRegions[mPreviewSlot-1].width();
  if (mZoomLabel) mZoomLabel->setText(mFrameIsDetail[mPreviewSlot-1] ?
    (detailZoom <= 1.001 ? QString("1:1") : QString("%1× pixels").arg(detailZoom,0,'f',1)) :
    QString("%1×").arg(1.0/mZoomRegions[mPreviewSlot-1].width(),0,'f',1));
  if (mFitPreviewButton) mFitPreviewButton->setEnabled(!mAutofocus->active() && !mFocusPreparing && !image.isNull());
  ui->group_preview->setTitle(QString("Preview — PCH%1").arg(mPreviewSlot));
  if (image.isNull()) {
    ui->label_mainPreview->setPixmap(QPixmap());
    ui->label_mainPreview->setText("Capture an image or enable live view.");
  } else {
    ui->label_mainPreview->setText(QString());
    ui->label_mainPreview->setPixmap(focusPreview(image,ui->label_mainPreview));
  }
  if (mFullscreenLabel && mFullscreen->isVisible()) {
    if (image.isNull()) { mFullscreenLabel->clear(); mFullscreenLabel->setText("No image for this slot. Esc to close."); }
    else { mFullscreenLabel->setText(QString()); mFullscreenLabel->setPixmap(focusPreview(image,mFullscreenLabel)); }
  }
}
void MainWindow::openFullscreen() {
  if (!mFullscreen) {
    mFullscreen = new QDialog(this); mFullscreen->setObjectName("fullscreenPreview");
    mFullscreen->setWindowTitle("Sigma Control — Preview (Esc to close)");
    mFullscreen->setStyleSheet("background:black;");
    auto layout = new QVBoxLayout(mFullscreen); layout->setContentsMargins(0,0,0,0);
    mFullscreenLabel = new QLabel("Capture an image or enable live view. Esc to close.", mFullscreen);
    mFullscreenLabel->setObjectName("fullscreenPreviewImage");
    mFullscreenLabel->installEventFilter(this); mFullscreenLabel->setCursor(Qt::CrossCursor);
    mFullscreenLabel->setToolTip(ui->label_mainPreview->toolTip());
    mFullscreenLabel->setAlignment(Qt::AlignCenter); mFullscreenLabel->setStyleSheet("color:white;");
    mFullscreenLabel->setMinimumSize(1,1); mFullscreenLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Ignored);
    layout->addWidget(mFullscreenLabel); mFullscreen->installEventFilter(this);
    connect(mFullscreen, &QDialog::finished, this, [this] { mLive->setTargetSize(QSize(1280,720)); });
  }
  mFullscreen->setGeometry(screen()->geometry()); mFullscreen->showFullScreen();
  const auto screenSize = mFullscreen->screen()->size() * mFullscreen->screen()->devicePixelRatio();
  mLive->setTargetSize(screenSize); renderPreview();
}
const QImage& MainWindow::displayedImage() const {
  if (!mLiveToggle->isChecked() && mCapturedImageSlot==mPreviewSlot &&
      mCapturedImagePath==mCapturedTiffPaths[mPreviewSlot-1] && !mCapturedImage.isNull())
    return mCapturedImage;
  return mPreviewFrames[mPreviewSlot-1];
}

void MainWindow::showLastCapture() {
  const int slot=mPreviewSlot;
  const auto path=mCapturedTiffPaths[slot-1];
  const auto generation=++mCaptureLoadGeneration;
  auto show = [this] {
    const auto size=mCapturedImage.size();
    mFrameIsDetail[mPreviewSlot-1]=false;
    mSensorSizes[mPreviewSlot-1]=size;
    mFrameRegions[mPreviewSlot-1]=QRectF(0,0,1,1);
    mFrameCoordinatesValid[mPreviewSlot-1]=true;
    mLiveStatus->setText(QString("Last capture — %1 × %2 pixels | %3")
      .arg(size.width()).arg(size.height()).arg(QFileInfo(mCapturedImagePath).fileName()));
    renderPreview();
  };
  if (path.isEmpty()) return;
  if (mCapturedImageSlot==slot && mCapturedImagePath==path && !mCapturedImage.isNull()) { show(); return; }
  mCapturedImage=QImage(); mCapturedImageSlot=-1; mCapturedImagePath.clear();
  mLiveStatus->setText("Loading full-resolution TIFF…");
  auto watcher=new QFutureWatcher<QPair<QImage,QString>>(this);
  connect(watcher,&QFutureWatcher<QPair<QImage,QString>>::finished,this,[this,watcher,slot,path,generation,show] {
    const auto result=watcher->result(); watcher->deleteLater();
    if (generation!=mCaptureLoadGeneration || mLiveToggle->isChecked() || slot!=mPreviewSlot ||
        path!=mCapturedTiffPaths[slot-1]) return;
    if (result.first.isNull()) {
      mLiveStatus->setText("Full-resolution TIFF load failed: "+result.second);
      onPanelStatusMessage(slot,mLiveStatus->text()); return;
    }
    mCapturedImage=result.first; mCapturedImageSlot=slot; mCapturedImagePath=path; show();
  });
  watcher->setFuture(QtConcurrent::run([path] {
    QString error; auto image=TiffWriter::readGray16Display(path,&error);
    return qMakePair(image,error);
  }));
}

void MainWindow::onPanelPreviewSaved(int slot1, const QString& path) {
  if (slot1 < 1 || slot1 > 8) return;
  QImage image(path);
  if (image.isNull()) { onPanelStatusMessage(slot1, "Preview load failed: " + path); return; }
  mPreviewFrames[slot1-1] = image;
  mFrameIsDetail[slot1-1]=false;
  mFrameRegions[slot1-1]=QRectF(0,0,1,1); mFrameCoordinatesValid[slot1-1]=true;
  if (slot1 == mPreviewSlot) renderPreview();
}
void MainWindow::onLensLedChanged(int slot1, DevicePanel::LedState state)
{
  QWidget* led = nullptr;
  switch (slot1)
  {
    case 1: led = ui->led_lens1; break;
    case 2: led = ui->led_lens2; break;
    case 3: led = ui->led_lens3; break;
    case 4: led = ui->led_lens4; break;
    case 5: led = ui->led_lens5; break;
    case 6: led = ui->led_lens6; break;
    case 7: led = ui->led_lens7; break;
    case 8: led = ui->led_lens8; break;
    default: break;
  }
  setLed(led, state);
  updateCaptureAllEnabled();
}

void MainWindow::onCameraLedChanged(int slot1, DevicePanel::LedState state)
{
  if (slot1 == mPreviewSlot) updatePreviewControls();
  QWidget* led = nullptr;
  switch (slot1)
  {
    case 1: led = ui->led_cam1; break;
    case 2: led = ui->led_cam2; break;
    case 3: led = ui->led_cam3; break;
    case 4: led = ui->led_cam4; break;
    case 5: led = ui->led_cam5; break;
    case 6: led = ui->led_cam6; break;
    case 7: led = ui->led_cam7; break;
    case 8: led = ui->led_cam8; break;
    default: break;
  }
  setLed(led, state);
  updateCaptureAllEnabled();
}

void MainWindow::onPanelStatusMessage(int slot1, const QString& msg)
{
  const QString line = QString("[PCH%1] %2").arg(slot1).arg(msg);

  if (ui->statusbar)
    ui->statusbar->showMessage(line, 5000);

  if (ui->text_mainDebug)
  {
    ui->text_mainDebug->appendPlainText(line);
    auto* sb = ui->text_mainDebug->verticalScrollBar();
    if (sb) sb->setValue(sb->maximum());
  }

  writeLogLine(line);
}


QRect MainWindow::previewCrop() const {
  const auto& image=displayedImage();
  if (image.isNull()) return QRect();
  const auto view=mFrameIsDetail[mPreviewSlot-1] ? mDetailZoomRegions[mPreviewSlot-1] :
    (mAutofocus->active() || mFocusPreparing) ? QRectF(0,0,1,1) : mZoomRegions[mPreviewSlot-1];
  const int width=std::clamp(qRound(view.width()*image.width()),1,image.width());
  const int height=std::clamp(qRound(view.height()*image.height()),1,image.height());
  return QRect(std::clamp(qRound(view.x()*image.width()),0,image.width()-width),
               std::clamp(qRound(view.y()*image.height()),0,image.height()-height),width,height);
}
QRect MainWindow::previewImageRect(QLabel* label) const {
  const QSize pixels=previewCrop().size();
  const QSize shown=mFrameIsDetail[mPreviewSlot-1] ? displayedImage().size()/label->devicePixelRatioF() :
    pixels.scaled(label->contentsRect().size(),Qt::KeepAspectRatio);
  const auto content=label->contentsRect();
  return QRect(QPoint(content.x()+(content.width()-shown.width())/2,
                      content.y()+(content.height()-shown.height())/2),shown);
}
QRectF MainWindow::visibleSensorRegion() const {
  const auto& image=displayedImage();
  if (image.isNull()) return QRectF();
  const auto crop=previewCrop(); const auto frame=mFrameRegions[mPreviewSlot-1];
  return QRectF(frame.x()+double(crop.x())/image.width()*frame.width(),
                frame.y()+double(crop.y())/image.height()*frame.height(),
                double(crop.width())/image.width()*frame.width(),
                double(crop.height())/image.height()*frame.height());
}
void MainWindow::fitPreview() {
  if (mAutofocus->active() || mFocusPreparing) return;
  mPreviewPanning=false;
  if(mPanLabel) mPanLabel->setCursor(Qt::CrossCursor);
  auto& view=mFrameIsDetail[mPreviewSlot-1] ? mDetailZoomRegions[mPreviewSlot-1] : mZoomRegions[mPreviewSlot-1];
  view=QRectF(0,0,1,1); renderPreview();
}
void MainWindow::zoomPreview(QLabel* label,const QPoint& position,double steps) {
  const bool detail=mFrameIsDetail[mPreviewSlot-1];
  if ((!detail && (mAutofocus->active() || mFocusPreparing)) || displayedImage().isNull()) return;
  const auto shown=previewImageRect(label);
  if(shown.isEmpty() || !shown.contains(position)) return;
  mPreviewPanning=false;
  label->setCursor(Qt::CrossCursor);
  auto& view=detail ? mDetailZoomRegions[mPreviewSlot-1] : mZoomRegions[mPreviewSlot-1];
  const double zoom=std::clamp(std::pow(1.25,steps)/view.width(),1.0,128.0);
  const QPointF relative(double(position.x()-shown.x())/shown.width(),double(position.y()-shown.y())/shown.height());
  const QPointF anchor(view.x()+relative.x()*view.width(),view.y()+relative.y()*view.height());
  const double extent=1.0/zoom;
  const QPointF centre(anchor.x()+(.5-relative.x())*extent,anchor.y()+(.5-relative.y())*extent);
  view=QRectF(std::clamp(centre.x()-extent/2,0.0,1.0-extent),
              std::clamp(centre.y()-extent/2,0.0,1.0-extent),extent,extent);
  renderPreview();
}

QPixmap MainWindow::focusPreview(const QImage& image, QLabel* label) const {
  const int slot=mPreviewSlot-1;
  QPixmap pixmap;
  if (mFrameIsDetail[slot]) {
    // Nearest-neighbor enlargement keeps individual acquired pixels visible.
    pixmap=QPixmap::fromImage(image.copy(previewCrop()).scaled(image.size(),Qt::IgnoreAspectRatio,Qt::FastTransformation));
  } else
  pixmap=QPixmap::fromImage(image.copy(previewCrop()).scaled(label->contentsRect().size(),Qt::KeepAspectRatio,Qt::SmoothTransformation));
  if (pixmap.isNull() || !mFrameCoordinatesValid[slot]) return pixmap;
  const auto frame=visibleSensorRegion();
  QPainter painter(&pixmap); painter.setPen(QPen(QColor("#ffdd00"),2));
  QPointF centre=mFocusCenters[slot];
  if (!mSensorSizes[slot].isEmpty()) {
    const auto sensor=mSensorSizes[slot]; const auto roi=focusRectangle(centre,sensor,mFocusSizes[slot]);
    const QRectF sensorBox(double(roi.x())/sensor.width(),double(roi.y())/sensor.height(),
                           double(roi.width())/sensor.width(),double(roi.height())/sensor.height());
    QRectF box((sensorBox.x()-frame.x())/frame.width()*pixmap.width(),
               (sensorBox.y()-frame.y())/frame.height()*pixmap.height(),
               sensorBox.width()/frame.width()*pixmap.width(),sensorBox.height()/frame.height()*pixmap.height());
    painter.drawRect(box.adjusted(1,1,-1,-1));
    centre=sensorBox.center();
  }
  const QPointF cross((centre.x()-frame.x())/frame.width()*pixmap.width(),
                      (centre.y()-frame.y())/frame.height()*pixmap.height());
  painter.drawLine(cross-QPointF(7,0),cross+QPointF(7,0));
  painter.drawLine(cross-QPointF(0,7),cross+QPointF(0,7));
  painter.end();
  if (mFrameIsDetail[slot]) pixmap.setDevicePixelRatio(label->devicePixelRatioF());
  return pixmap;
}
void MainWindow::selectFocusRegion(QLabel* label, const QPoint& position, bool centre) {
  if (mAutofocus->active() || mFocusPreparing) return;
  const int slot=mPreviewSlot-1;
  if (displayedImage().isNull() || !mFrameCoordinatesValid[slot]) return;
  const QRect imageRect=previewImageRect(label);
  const QSize shown=imageRect.size();
  if (shown.isEmpty()) return;
  if (!imageRect.contains(position)) return; // Ignore letterbox/pillarbox margins.
  const auto region=visibleSensorRegion();
  mFocusCenters[slot]=centre ? QPointF(0.5,0.5) :
    QPointF(region.x()+double(position.x()-imageRect.x())/shown.width()*region.width(),
            region.y()+double(position.y()-imageRect.y())/shown.height()*region.height());
  mLive->setFocusCenter(mFocusCenters[slot]); mFocusResult.clear(); renderPreview();
  onPanelStatusMessage(mPreviewSlot,QString("Focus ROI selected at %1%, %2% of sensor%3")
    .arg(mFocusCenters[slot].x()*100,0,'f',1).arg(mFocusCenters[slot].y()*100,0,'f',1)
    .arg(mSensorSizes[slot].isEmpty() ? " — start live view to show the box" : (mFocusSizes[slot] ? QString(" (%1 × %1 sensor pixels)").arg(mFocusSizes[slot]) : QString(" (1024 × 768, clamped at edges)"))));
}
bool MainWindow::eventFilter(QObject* obj, QEvent* event)
{
  const bool preview=obj==ui->label_mainPreview || obj==mFullscreenLabel;
  if ((preview || obj==mFullscreen) && event->type()==QEvent::Resize)
    QTimer::singleShot(0,this,&MainWindow::renderPreview);
  if (preview && event->type()==QEvent::Wheel) {
    auto wheel=static_cast<QWheelEvent*>(event);
    const double steps=wheel->angleDelta().y()!=0 ? wheel->angleDelta().y()/120.0 : wheel->pixelDelta().y()/100.0;
    zoomPreview(static_cast<QLabel*>(obj),wheel->position().toPoint(),steps);
    wheel->accept(); return true;
  }
  if (preview && event->type()==QEvent::MouseButtonPress) {
    auto mouse=static_cast<QMouseEvent*>(event); auto label=static_cast<QLabel*>(obj);
    if(mouse->button()==Qt::MiddleButton && !mAutofocus->active() && !mFocusPreparing &&
       !displayedImage().isNull() && previewImageRect(label).contains(mouse->pos())) {
      mPreviewPanning=true; mPanLabel=label; mPanSlot=mPreviewSlot;
      mPanStart=mouse->pos(); mPanRegion=mFrameIsDetail[mPreviewSlot-1] ? mDetailZoomRegions[mPreviewSlot-1] : mZoomRegions[mPreviewSlot-1];
      mPanDisplaySize=previewImageRect(label).size(); label->setCursor(Qt::ClosedHandCursor); return true;
    }
  }
  if (preview && event->type()==QEvent::MouseMove && mPreviewPanning && obj==mPanLabel && mPanSlot==mPreviewSlot) {
    auto mouse=static_cast<QMouseEvent*>(event);
    if(!mAutofocus->active() && !mFocusPreparing) {
      const QPoint delta=mouse->pos()-mPanStart;
      auto& view=mFrameIsDetail[mPreviewSlot-1] ? mDetailZoomRegions[mPreviewSlot-1] : mZoomRegions[mPreviewSlot-1];
      view=QRectF(std::clamp(mPanRegion.x()-double(delta.x())/mPanDisplaySize.width()*mPanRegion.width(),0.0,1.0-mPanRegion.width()),
                  std::clamp(mPanRegion.y()-double(delta.y())/mPanDisplaySize.height()*mPanRegion.height(),0.0,1.0-mPanRegion.height()),
                  mPanRegion.width(),mPanRegion.height()); renderPreview();
    }
    return true;
  }
  if (preview && event->type()==QEvent::MouseButtonDblClick) return true;
  if (preview && event->type()==QEvent::MouseButtonRelease) {
    auto mouse=static_cast<QMouseEvent*>(event);
    if(mouse->button()==Qt::MiddleButton) {
      mPreviewPanning=false; static_cast<QLabel*>(obj)->setCursor(Qt::CrossCursor); return true;
    }
    if (mouse->button()==Qt::LeftButton || mouse->button()==Qt::RightButton) {
      selectFocusRegion(static_cast<QLabel*>(obj),mouse->pos(),mouse->button()==Qt::RightButton); return true;
    }
  }
  return QMainWindow::eventFilter(obj,event);
}

void MainWindow::onPanelCaptureSaved(int slot1, const QString& path)
{
  mLastCapturedTiffPath = path;
  if (slot1>=1 && slot1<=8) {
    mCapturedTiffPaths[slot1-1]=QFileInfo(path).absoluteFilePath();
    QSettings("HyperK","SigmaControl").setValue(QString("pch%1/lastCaptureTiff").arg(slot1),mCapturedTiffPaths[slot1-1]);
    if (slot1==mPreviewSlot && !mLiveToggle->isChecked()) showLastCapture();
  }
  if (mCaptureAllTotal > 0)
  {
    mCaptureAllDone++;
    ui->progress_captureAll->setValue(mCaptureAllDone);
    ui->label_captureAllStatus->setText(QString("%1/%2 done").arg(mCaptureAllDone).arg(mCaptureAllTotal));

    if (mCaptureAllDone >= mCaptureAllTotal)
    {
      ui->label_captureAllStatus->setText(QString("Capture all complete (%1/%2)").arg(mCaptureAllDone).arg(mCaptureAllTotal));
      mCaptureAllTotal = 0;
      mCaptureAllDone = 0;
    }
  }

  onPanelStatusMessage(slot1, "Capture saved: " + path);

}

void MainWindow::updateCaptureAllEnabled()
{
  bool anyCamConnected = false;
  for (auto* p : mPanels)
  {
    if (p && p->cameraConnected())
    {
      anyCamConnected = true;
      break;
    }
  }
  ui->btn_captureAll->setEnabled(anyCamConnected);
}

void MainWindow::applyCameraToAll()
{
  DevicePanel* src = panelAtTab(ui->tabWidget_devices->currentIndex());
  if (!src) return;

  const auto s = src->cameraSettings();

  const bool onlyConnected = ui->check_onlyConnected->isChecked();
  const bool skipBusy = ui->check_skipBusy->isChecked();
  Q_UNUSED(skipBusy);

  for (auto* p : mPanels)
  {
    if (!p) continue;
    if (onlyConnected && !p->cameraConnected())
      continue;
    p->setCameraSettings(s);
  }

  ui->label_captureAllStatus->setText("Applied camera settings to all");
  onPanelStatusMessage(src->slotIndex(), "Applied camera settings to eligible slots");
}

void MainWindow::applyLensToAll()
{
  DevicePanel* src = panelAtTab(ui->tabWidget_devices->currentIndex());
  if (!src) return;

  const auto s = src->lensSettings();

  const bool onlyConnected = ui->check_onlyConnected->isChecked();
  const bool skipBusy = ui->check_skipBusy->isChecked();
  Q_UNUSED(skipBusy);

  for (auto* p : mPanels)
  {
    if (!p) continue;
    if (onlyConnected && !p->lensConnected())
      continue;
    p->setLensSettings(s);
  }

  ui->label_captureAllStatus->setText("Applied lens settings to all");
  onPanelStatusMessage(src->slotIndex(), "Applied lens settings to eligible slots");
}

void MainWindow::applyAllToAll()
{
  applyCameraToAll();
  applyLensToAll();
  ui->label_captureAllStatus->setText("Applied all settings to all");
}

void MainWindow::captureAll()
{
  const bool onlyConnected = ui->check_onlyConnected->isChecked();
  const bool skipBusy = ui->check_skipBusy->isChecked();
  Q_UNUSED(skipBusy);

  int total = 0;
  for (auto* p : mPanels)
  {
    if (!p) continue;
    if (onlyConnected && !p->cameraConnected())
      continue;
    total++;
  }

  if (total == 0)
  {
    ui->label_captureAllStatus->setText("No eligible cameras");
    return;
  }

  mCaptureAllTotal = total;
  mCaptureAllDone = 0;
  ui->progress_captureAll->setMaximum(total);
  ui->progress_captureAll->setValue(0);
  ui->label_captureAllStatus->setText(QString("Capturing %1...").arg(total));

  for (auto* p : mPanels)
  {
    if (!p) continue;
    if (onlyConnected && !p->cameraConnected())
      continue;
    p->capture();
  }
}