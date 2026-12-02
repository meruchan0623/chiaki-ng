#include <QGuiApplication>
#include <QFile>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickRenderControl>
#include <QQuickWindow>
#include <QRegularExpression>
#include <QDebug>
#include <cstdlib>
#include <memory>

static void check(bool result, const char *name)
{
    if (!result) {
        qCritical() << "FAIL:" << name;
        std::exit(1);
    }
    qInfo() << "PASS:" << name;
}

int main(int argc, char **argv)
{
    QGuiApplication app(argc, argv);
    QQuickRenderControl renderControl;
    QQuickWindow scene(&renderControl);
    QWindow nativeWindow;
    nativeWindow.resize(1280, 720);
    nativeWindow.show();
    QQmlEngine engine;
    engine.rootContext()->setContextProperty("nativeWindow", &nativeWindow);

    // Evaluate the actual production predicate in the same hidden render-control
    // scene as StreamView, with controlled session/menu state and a native window.
    QFile source(argc > 1 ? QString::fromLocal8Bit(argv[1]) : QStringLiteral(STREAM_VIEW_PATH));
    check(source.open(QIODevice::ReadOnly), "read production StreamView");
    const auto match = QRegularExpression("readonly property bool streamStatsVisible: ([^\\n]+)")
        .match(QString::fromUtf8(source.readAll()));
    check(match.hasMatch(), "find production visibility predicate");
    QQmlComponent component(&engine);
    const QByteArray qml = QString(R"(
import QtQuick
import QtQuick.Window
Item {
    id: view
    readonly property var hostWindow: view.Window.window
    property bool sessionLoading: false
    property bool sessionError: false
    property alias menuOpen: menuController.open
    property alias menuClosing: menuController.closing
    property alias enabledStats: fakeSettings.showStreamStats
    property alias audioVideoDisabled: fakeSettings.audioVideoDisabled
    property alias connectedSession: chiaki.session
    readonly property bool streamStatsVisible: %1
    QtObject { id: fakeSettings; property bool showStreamStats: true; property int audioVideoDisabled: 0 }
    QtObject { id: chiaki; property var window: nativeWindow; property var session: ({}); property var settings: fakeSettings }
    QtObject { id: menuController; property bool open: false; property bool closing: false }
}
)").arg(match.captured(1)).toUtf8();
    // Substitute only the singleton name with the fixture backend; preserve
    // the production predicate, including its choice of window.
    QByteArray data = qml;
    data.replace("Chiaki.", "chiaki.");
    component.setData(data, QUrl());
    std::unique_ptr<QObject> object(component.create());
    if (!object) qCritical() << component.errors();
    check(bool(object), "load visibility fixture");
    auto *item = qobject_cast<QQuickItem *>(object.get());
    item->setParentItem(scene.contentItem());
    auto visible = [&]() { QCoreApplication::processEvents(); return object->property("streamStatsVisible").toBool(); };
    check(!scene.isVisible(), "render-control window remains hidden");
    check(visible(), "stats shown over visible native stream window");
    object->setProperty("enabledStats", false);
    check(!visible(), "setting disables stats");
    object->setProperty("enabledStats", true);
    check(visible(), "setting enables stats immediately");
    for (const char *property : {"menuOpen", "menuClosing", "sessionLoading", "sessionError"}) {
        object->setProperty(property, true);
        check(!visible(), property);
        object->setProperty(property, false);
        check(visible(), "stats restored");
    }
    object->setProperty("audioVideoDisabled", 2);
    check(!visible(), "video disabled hides stats");
    object->setProperty("audioVideoDisabled", 0);
    nativeWindow.showMinimized();
    check(!visible(), "minimized native window hides stats");
    nativeWindow.showNormal();
    check(visible(), "restored native window shows stats");
    nativeWindow.showFullScreen();
    check(visible(), "fullscreen native window shows stats");
    nativeWindow.showNormal();
    check(visible(), "leaving fullscreen preserves stats");
    nativeWindow.hide();
    check(!visible(), "hidden native window hides stats");
    nativeWindow.show();
    check(visible(), "reshown native window shows stats");
    object->setProperty("connectedSession", QVariant::fromValue(nullptr));
    check(!visible(), "session end hides stats");
}
