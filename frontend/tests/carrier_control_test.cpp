#include "VersionCheck.h"
#include <QCheckBox>
#include <QNetworkInterface>
#include <QtTest>
#include <QTcpServer>
#include <QTcpSocket>
#include <QJsonDocument>
#include <QJsonObject>
#include <QPushButton>
#include <QLabel>
#include <QTemporaryDir>
#include <QSettings>
#include <QTabWidget>
#include <QLineEdit>
#include <QSpinBox>
#include <QComboBox>
#include <QSlider>
#include <QGroupBox>
#include <QScrollArea>
#include "LensClient.h"
#include "DevicePanel.h"
#include "CameraClient.h"

class FakeBridge : public QTcpServer {
public:
  bool enabled=false, supported=true, legacyStatus=false;
  int powerCommands=0, cameraStatusCommands=0, carrierCommands=0;
  FakeBridge() {
    listen(QHostAddress::LocalHost);
    connect(this,&QTcpServer::newConnection,this,[this] {
      while (hasPendingConnections()) {
        auto socket=nextPendingConnection();
        connect(socket,&QTcpSocket::readyRead,this,[this,socket] {
          while (socket->canReadLine()) {
            auto req=QJsonDocument::fromJson(socket->readLine()).object();
            const auto cmd=req["cmd"].toString();
            if (cmd=="status") ++cameraStatusCommands;
            if (cmd=="carrier_read") ++carrierCommands;
            if (cmd=="camera_power") { enabled=req["enabled"].toBool(); ++powerCommands; }
            QJsonObject reply{{"ok",true},{"cmd",cmd},{"connected",enabled},
                              {"diagnostics",QJsonObject{{"live_active",false}}}};
            if (supported) reply["carrier"]=QJsonObject{{"available",true},{"camera_enabled",enabled},
              {"camera_fault_active",false},
              {"camera_12V",QJsonObject{{"load_V",enabled?12.22:0.0},{"current_A",0.21}}},
              {"system_5V",QJsonObject{{"load_V",5.17},{"current_A",0.20}}},
              {"temperature",QJsonObject{{"temperature_C",22.25}}}};
            if (legacyStatus && cmd=="status") reply.remove("cmd");
            socket->write(QJsonDocument(reply).toJson(QJsonDocument::Compact)+"\n");
          }
        });
      }
    });
  }
  QString endpoint() const { return QString("tcp:127.0.0.1:%1").arg(serverPort()); }
};

class CarrierUiTest: public QObject {
  Q_OBJECT
private slots:
  void legacyCameraStatusEnablesCapture() {
    FakeBridge bridge; bridge.enabled=true; bridge.supported=false; bridge.legacyStatus=true;
    DevicePanel panel;
    auto cam=panel.findChild<CameraClient*>("cameraClient"); QVERIFY(cam);
    QSignalSpy ready(cam,&CameraClient::cameraReadyChanged);
    QVERIFY(cam->connectToEndpoint(bridge.endpoint()));
    QTRY_VERIFY(!ready.isEmpty());
    QTRY_VERIFY(ready.last().at(0).toBool());
    QVERIFY(panel.findChild<QPushButton*>("btn_capture")->isEnabled());
    bridge.enabled=false;
    cam->requestStatus();
    QTRY_VERIFY(!ready.last().at(0).toBool());
    QVERIFY(!panel.findChild<QPushButton*>("btn_capture")->isEnabled());
    cam->disconnect();
  }
  void componentComparison() {
    const QString file = "teensy_bridge.py";
    QJsonObject bridge{{"state", "running"}, {"files", QJsonObject{{file, VersionCheck::fingerprint(file)}}}};
    QCOMPARE(VersionCheck::bridge(bridge,file), QString("current"));
    bridge["state"] = "restart";
    QCOMPARE(VersionCheck::bridge(bridge,file), QString("restart needed"));
    bridge["files"] = QJsonObject{{file, QString(64, '0')}};
    QVERIFY(VersionCheck::bridge(bridge,file).contains("update"));
    QCOMPARE(VersionCheck::bridge({},file), QString("unknown"));
    QVERIFY(VersionCheck::firmware("").startsWith("unknown"));
    QVERIFY(VersionCheck::firmware("1.0.0").startsWith("update"));
    QVERIFY(!VersionCheck::firmware("99.0.0").startsWith("update"));
  }
  void automaticClockSync() {
    QHostAddress address;
    for (const auto &ip : QNetworkInterface::allAddresses())
      if (!ip.isLoopback() && ip.protocol() == QAbstractSocket::IPv4Protocol) { address = ip; break; }
    if (address.isNull()) QSKIP("No non-loopback IPv4 interface");
    QTcpServer server;
    QVERIFY(server.listen(address));
    QTemporaryDir dir;
    QFile mock(dir.filePath("ssh"));
    QVERIFY(mock.open(QIODevice::WriteOnly));
    mock.write(R"SH(#!/bin/sh
[ -n "$TEST_CLOCK_HOST" ] || exit 1
case "$*" in
  *BatchMode=yes*StrictHostKeyChecking=yes*"$TEST_CLOCK_HOST python3 -IS -")
    /bin/cat >/dev/null
    echo '{"host":"pch3","asi":{"state":"stopped"},"firmware":"1.0.0"}'
    exit 0 ;;
  *BatchMode=yes*StrictHostKeyChecking=yes*"$TEST_CLOCK_HOST sudo -n /usr/local/sbin/sigma-pch-clock") ;;
  *) exit 2 ;;
esac
echo READY
read -r host stamp
[ "$host" = pch3 ] || exit 3
echo "OK $host $stamp 1234"
)SH");
    mock.close();
    QVERIFY(mock.setPermissions(QFile::ReadOwner|QFile::ExeOwner));
    DevicePanel panel;
    panel.setSlotIndex(3);
    QSignalSpy log(&panel, &DevicePanel::statusMessage);
    auto lens = panel.findChild<LensClient*>();
    const auto path = qgetenv("PATH");
    qputenv("TEST_CLOCK_HOST", address.toString().toLatin1());
    qputenv("PATH", dir.path().toUtf8());
    const bool connected = lens->connectToEndpoint(QString("tcp:%1:%2").arg(address.toString()).arg(server.serverPort()));
    qputenv("PATH", path);
    qunsetenv("TEST_CLOCK_HOST");
    QVERIFY(connected);
    auto verified = [&] {
      for (const auto &event : log)
        if (event.at(1).toString().contains("verified (correction 1234 ms)")) return true;
      return false;
    };
    QTRY_VERIFY(verified());
    auto versions = panel.findChild<QLabel*>("componentVersions");
    QVERIFY(versions);
    QTRY_VERIFY(versions->text().contains("Firmware: update 1.0.0"));
    QVERIFY(versions->text().contains("ASI bridge: stopped"));
    QVERIFY(versions->text().contains("Teensy bridge: unknown"));
    lens->telemetryUpdated({{"ID","3"},{"S","RegularMessaging"},{"FW","2.0.0"}});
    QVERIFY(versions->text().contains("Firmware: 2.0.0 current"));
    log.clear();
    qputenv("PATH", dir.path().toUtf8());
    panel.findChild<QPushButton*>("syncHostClock")->click();
    qputenv("PATH", path);
    QTRY_VERIFY(!log.isEmpty());
    QVERIFY(log.last().at(1).toString().contains("sync failed"));
    QVERIFY(lens->isConnected());
    lens->disconnect();
    QVERIFY(versions->isHidden());
    qputenv("PATH", dir.path().toUtf8());
    const bool reconnected = lens->connectToEndpoint(QString("tcp:%1:%2").arg(address.toString()).arg(server.serverPort()));
    qputenv("PATH", path);
    QVERIFY(reconnected);
    QTRY_VERIFY(versions->text().contains("check SSH access"));
    QVERIFY(lens->isConnected());
  }
  void rawLensEntryAndFocusDirection() {
    DevicePanel panel;
    QTcpServer server; QVERIFY(server.listen(QHostAddress::LocalHost));
    auto lens=panel.findChild<LensClient*>(); QVERIFY(lens);
    QVERIFY(lens->connectToEndpoint(QString("tcp:127.0.0.1:%1").arg(server.serverPort())));
    QTRY_VERIFY(server.hasPendingConnections());
    auto socket=server.nextPendingConnection(); QByteArray commands;
    connect(socket,&QTcpSocket::readyRead,&server,[&] { commands+=socket->readAll(); });
    lens->telemetryUpdated({{"ID","1"},{"S","RegularMessaging"},{"F","9000"},{"A","4352"}});
    auto focus=panel.findChild<QSpinBox*>("focusRawInput");
    auto aperture=panel.findChild<QSpinBox*>("apertureRawInput");
    auto format=panel.findChild<QComboBox*>("rawNumberFormat");
    auto slider=panel.findChild<QSlider*>("focusValueSlider");
    QVERIFY(focus && aperture && format && slider && focus->isEnabled());
    auto type=[](QSpinBox* input,const QString& text) {
      auto edit=input->findChild<QLineEdit*>(); edit->selectAll();
      QTest::keyClicks(edit,text); QTest::keyClick(edit,Qt::Key_Return);
    };
    type(focus,"9100"); type(aperture,"5000");
    QCOMPARE(slider->value(),9100); QCOMPARE(panel.lensSettings().apertureRaw,5000);
    format->setCurrentIndex(1);
    QCOMPARE(focus->value(),9100); QCOMPARE(aperture->value(),5000);
    QVERIFY(focus->text().startsWith("0x"));
    type(focus,"0x2330"); type(aperture,"0x1400");
    QCOMPARE(focus->value(),9008); QCOMPARE(slider->value(),9008);
    QCOMPARE(aperture->value(),5120);
    QTest::qWait(30);
    QVERIFY(!commands.contains("SF ") && !commands.contains("SA "));
    panel.findChild<QPushButton*>("btn_focusSet")->click();
    panel.findChild<QPushButton*>("btn_apertureSet")->click();
    QTRY_VERIFY(commands.contains("SF 9008\n") && commands.contains("SA 5120\n"));
    QVERIFY(slider->invertedAppearance()); QVERIFY(slider->invertedControls());
    QTest::keyClick(slider,Qt::Key_Right); QCOMPARE(slider->value(),9007);
    panel.findChild<QPushButton*>("incrementFocusButton")->click(); QCOMPARE(slider->value(),9006);
    panel.findChild<QPushButton*>("decrementFocusButton")->click(); QCOMPARE(slider->value(),9007);
    QCOMPARE(focus->value(),9007);
    format->setCurrentIndex(0); QCOMPARE(focus->value(),9007);
    QCOMPARE(focus->displayIntegerBase(),10); QCOMPARE(aperture->displayIntegerBase(),10);
    slider->setValue(slider->minimum());
    panel.findChild<QPushButton*>("incrementFocusButton")->click(); QCOMPARE(slider->value(),slider->minimum());
    if(qEnvironmentVariableIsSet("LENS_SCREENSHOT")) {
      panel.resize(650,1100); panel.show(); QTest::qWait(30);
      QVERIFY(panel.findChild<QGroupBox*>("group_lens")->grab().save(qEnvironmentVariable("LENS_SCREENSHOT")));
    }
    panel.setAutofocusActive(true); QVERIFY(!focus->isEnabled() && !aperture->isEnabled());
    panel.setAutofocusActive(false);
    lens->disconnect();
  }
  void perCameraPowerAndReadouts() {
    QTemporaryDir settings;
    QSettings::setPath(QSettings::NativeFormat,QSettings::UserScope,settings.path());
    FakeBridge first, second;
    DevicePanel panel, other;
    auto cam=panel.findChild<CameraClient*>("cameraClient");
    auto carrier=panel.findChild<CameraClient*>("carrierClient");
    auto cam2=other.findChild<CameraClient*>("carrierClient");
    auto on=panel.findChild<QPushButton*>("cameraPowerOn");
    auto off=panel.findChild<QPushButton*>("cameraPowerOff");
    auto label=panel.findChild<QLabel*>("carrierReadings");
    QVERIFY(cam && cam2 && on && off && label);
    QVERIFY(!on->isEnabled());
    QVERIFY(carrier->connectToEndpoint(first.endpoint()));
    QVERIFY(cam2->connectToEndpoint(second.endpoint()));
    QTRY_VERIFY(on->isEnabled());
    QTRY_VERIFY(label->text().contains("22.25"));
    QVERIFY(!cam->cameraReady());
    on->click();
    QTRY_VERIFY(first.enabled);
    QVERIFY(!cam->isConnected()); // Power works without opening the camera connection.
    QCOMPARE(first.cameraStatusCommands,0);
    QTRY_VERIFY(label->text().contains("12.220"));
    QVERIFY(!second.enabled);
    QCOMPARE(second.powerCommands,0);
    off->click();
    QTRY_VERIFY(!first.enabled);
    QTRY_VERIFY(!cam->cameraReady());
    QTRY_VERIFY(label->text().contains("0.000 V"));
    QCOMPARE(first.powerCommands,2);
    auto tabs=panel.findChild<QTabWidget*>("cameraControlTabs");
    QVERIFY(tabs);
    QCOMPARE(tabs->count(),3);
    QCOMPARE(tabs->tabText(0),QString("Camera + Lens"));
    QCOMPARE(tabs->tabText(1),QString("Power + Connection"));
    QCOMPARE(tabs->tabText(2),QString("Environment"));
    panel.resize(620,580);
    panel.show();
    QTest::qWait(20);
    QVERIFY2(panel.height()<=600,"Tabbed panel still forces a tall window");
    if (qEnvironmentVariableIsSet("CARRIER_SCREENSHOT")) {
      for (int page=0;page<tabs->count();++page) {
        tabs->setCurrentIndex(page);QTest::qWait(20);
        QVERIFY(panel.grab().save(qEnvironmentVariable("CARRIER_SCREENSHOT")+QString::number(page)+".png"));
      }
    }
    panel.resize(480,600);
    tabs->setCurrentIndex(1);
    panel.findChild<QLabel*>("value_lensState")->setText("RegularMessaging");
    QTest::qWait(20);
    auto powerScroll=qobject_cast<QScrollArea*>(tabs->widget(1));
    QVERIFY(powerScroll);
    QVERIFY2(powerScroll->widget()->width()<=powerScroll->viewport()->width(),"Power/connection page overflows horizontally");
    carrier->diagnosticsReceived(QJsonObject{{"live_active",true}});
    QVERIFY(!on->isEnabled());
    QVERIFY(panel.findChild<QLabel*>("carrierAvailability")->text().contains("Stop live view"));
    carrier->diagnosticsReceived(QJsonObject{{"live_active",false}});
    QVERIFY(on->isEnabled());
    carrier->carrierReceived(QJsonObject{{"available",false},{"platform","beagley_ai"},
      {"error","CM5 carrier not supported on BeagleY"}});
    QVERIFY(!on->isEnabled());
    QVERIFY(panel.findChild<QLabel*>("carrierAvailability")->text().contains("BeagleY"));
    // Independent sensor errors remain visible without disabling power control.
    carrier->carrierReceived(QJsonObject{{"available",true},{"camera_enabled",false},
      {"camera_fault_active",false},{"temperature",QJsonObject{{"error","sensor NACK"}}}});
    QVERIFY(label->text().contains("sensor NACK"));
    QVERIFY(on->isEnabled());
    QVERIFY(cam->connectToEndpoint(first.endpoint()));
    QTRY_VERIFY(first.cameraStatusCommands>0);
    cam->disconnect();
    QVERIFY(on->isEnabled()); // Camera disconnect does not disconnect host telemetry.
    carrier->disconnect();
    QVERIFY(!on->isEnabled());
    QVERIFY(label->text().contains("cleared"));
    cam2->disconnect();
  }
  void perPchDefaultsAndTemporaryOverrides() {
    QSettings settings("HyperK","SigmaControl");
    settings.clear();
    settings.setValue("pch1/host", "192.168.50.6"); // Ignore old saved overrides.
    for (int i=1;i<=8;++i) {
      DevicePanel panel; panel.setSlotIndex(i);
      QCOMPARE(panel.findChild<QLineEdit*>("edit_host")->text(),QString("192.168.50.%1").arg(i+1));
      QCOMPARE(panel.findChild<QSpinBox*>("spin_cameraPort")->value(),5001);
      QVERIFY(!panel.findChild<QLineEdit*>("edit_host")->isEnabled());
      QVERIFY(!panel.findChild<QCheckBox*>("check_editHost")->isChecked());
    }
    DevicePanel edited; edited.setSlotIndex(5);
    auto host = edited.findChild<QLineEdit*>("edit_host");
    auto unlock = edited.findChild<QCheckBox*>("check_editHost");
    unlock->setChecked(true);
    QVERIFY(host->isEnabled());
    host->setText("192.168.50.106");
    unlock->setChecked(false);
    QVERIFY(!host->isEnabled());
    QCOMPARE(host->text(),QString("192.168.50.106")); // Keep the session override.
    edited.findChild<QSpinBox*>("spin_lensPort")->setValue(5100);
    edited.saveEndpointSettings();
    DevicePanel restored; restored.setSlotIndex(5);
    QCOMPARE(restored.findChild<QLineEdit*>("edit_host")->text(),QString("192.168.50.6"));
    QVERIFY(!restored.findChild<QLineEdit*>("edit_host")->isEnabled());
    QVERIFY(!settings.contains("pch1/host"));
    QVERIFY(!settings.contains("pch5/host"));
    QCOMPARE(restored.findChild<QSpinBox*>("spin_lensPort")->value(),5100);
    restored.setSlotIndex(4);
    QCOMPARE(restored.findChild<QLineEdit*>("edit_host")->text(),QString("192.168.50.5"));
    QCOMPARE(restored.findChild<QSpinBox*>("spin_lensPort")->value(),5000);
  }
  void lensDisconnectCancelsRecovery() {
    QTcpServer lens,host;
    QVERIFY(lens.listen(QHostAddress::LocalHost));
    QVERIFY(host.listen(QHostAddress::LocalHost));
    LensClient client;
    client.setRecoveryEndpoint("127.0.0.1",host.serverPort());
    QVERIFY(client.connectToEndpoint(QString("tcp:127.0.0.1:%1").arg(lens.serverPort())));
    client.disconnect();
    QTest::qWait(3200);
    QVERIFY(!host.hasPendingConnections());
    QVERIFY(!client.isConnected());
  }
  void lensRestartOnce_data() {
    QTest::addColumn<bool>("healthyRetry");
    QTest::addColumn<bool>("refusedFirst");
    QTest::newRow("no-status-recovers")<<true<<false;
    QTest::newRow("tcp-refused-recovers")<<true<<true;
    QTest::newRow("missing-usb-fails-once")<<false<<false;
  }
  void lensRestartOnce() {
    QFETCH(bool,healthyRetry);
    QFETCH(bool,refusedFirst);
    qRegisterMetaType<QMap<QString,QString>>("QMap<QString,QString>");
    QTcpServer lens,host;
    QVERIFY(lens.listen(QHostAddress::LocalHost));
    const auto lensPort=lens.serverPort();
    if(refusedFirst) lens.close();
    QVERIFY(host.listen(QHostAddress::LocalHost));
    int restartRequests=0, lensConnections=0;
    connect(&lens,&QTcpServer::newConnection,this,[&]{
      while(lens.hasPendingConnections()) {
        auto socket=lens.nextPendingConnection(); ++lensConnections;
        connect(socket,&QTcpSocket::readyRead,this,[&,socket]{
          socket->readAll();
          if(healthyRetry && restartRequests) socket->write("ID:7,S:RegularMessaging,FP:9592\n");
        });
      }
    });
    connect(&host,&QTcpServer::newConnection,this,[&]{
      auto socket=host.nextPendingConnection();
      connect(socket,&QTcpSocket::readyRead,this,[&,socket]{
        if(!socket->canReadLine()) return;
        auto req=QJsonDocument::fromJson(socket->readLine()).object();
        if(req["cmd"]=="lens_bridge_restart") {
          ++restartRequests;
          if(refusedFirst) QVERIFY(lens.listen(QHostAddress::LocalHost,lensPort));
        }
        socket->write("{\"ok\":true,\"cmd\":\"lens_bridge_restart\"}\n");
      });
    });
    LensClient client;
    QSignalSpy telemetry(&client,&LensClient::telemetryUpdated);
    client.setRecoveryEndpoint("127.0.0.1",host.serverPort());
    QVERIFY(client.connectToEndpoint(QString("tcp:127.0.0.1:%1").arg(lensPort)));
    QTRY_COMPARE_WITH_TIMEOUT(restartRequests,1,5000);
    QTRY_COMPARE_WITH_TIMEOUT(lensConnections,refusedFirst?1:2,8000);
    if(healthyRetry) {QTRY_VERIFY_WITH_TIMEOUT(!telemetry.isEmpty(),2000); QVERIFY(client.isConnected());}
    else {QTRY_VERIFY_WITH_TIMEOUT(!client.isConnected(),6000);}
    QCOMPARE(restartRequests,1);
    client.disconnect();
  }
  void legacyBridgeDisablesPowerControls() {
    FakeBridge legacy; legacy.supported=false;
    DevicePanel panel;
    auto cam=panel.findChild<CameraClient*>("cameraClient");
    auto carrier=panel.findChild<CameraClient*>("carrierClient");
    QVERIFY(carrier->connectToEndpoint(legacy.endpoint()));
    QTRY_VERIFY(panel.findChild<QLabel*>("carrierReadings")->text().contains("no carrier support"));
    QVERIFY(!panel.findChild<QPushButton*>("cameraPowerOn")->isEnabled());
    cam->disconnect();
  }
};
QTEST_MAIN(CarrierUiTest)
#include "carrier_control_test.moc"
