/*
 * Swiftify, a spotify player for desktop
 * Copyright (C) 2026  shred0s
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "ViewRig.h"
#include "app/Fonts.h"

#include <QRegularExpression>
#include <QSignalSpy>

// Real top-level windows use the platform scene graph. Keep them separate
// from the texture tests, which use a headless graphics device on Windows.
class MainWindowTest : public QObject {
    Q_OBJECT

    using Rig = swiftify::testing::ViewRig;

private slots:
    void initTestCase()
    {
        swiftify::fonts::loadIconFont();
        swiftify::fonts::loadInterfaceFont();
        qputenv("QT_MAX_CACHED_GLYPH_SIZE", "512");
    }

    void init()
    {
        QTest::failOnWarning(QRegularExpression(QStringLiteral("^(?!(Populating font family aliases|.*QWaylandTextInputv3)).*")));
    }

    /// every way to a new playlist or the settings
    /// opens its dialog in the window itself
    void theWindowOpensItsEditors()
    {
        Rig rig;
        // the tray's menu is native, and the platform tests run on has none
        rig.settings.setTrayIcon(false);
        QQmlComponent component(&rig.engine, QUrl(QStringLiteral("qrc:/qt/qml/Swiftify/qml/Main.qml")));
        std::unique_ptr<QObject> window(component.create());
        QVERIFY2(window, qPrintable(component.errorString()));
        Rig::settle();
        QQmlComponent asker(&rig.engine);
        asker.setData("import QtQuick\nimport Swiftify\nQtObject {\n"
                      "    function newPlaylist() { UiState.beginCreatePlaylist() }\n"
                      "    function settings() { UiState.settingsRequested() }\n"
                      "}",
                      QUrl());
        std::unique_ptr<QObject> ask(asker.create());
        QVERIFY2(ask, qPrintable(asker.errorString()));
        const auto opened = [&](const char *type) -> QObject * {
            for (QObject *candidate : window->findChildren<QObject *>()) {
                if (QString::fromLatin1(candidate->metaObject()->className()).startsWith(QLatin1StringView(type))
                    && candidate->property("opened").toBool()) {
                    return candidate;
                }
            }
            return nullptr;
        };

        QVERIFY(QMetaObject::invokeMethod(ask.get(), "newPlaylist"));
        QTRY_VERIFY(opened("PlaylistEditor_QMLTYPE"));
        QMetaObject::invokeMethod(opened("PlaylistEditor_QMLTYPE"), "close");
        QTRY_VERIFY(!opened("PlaylistEditor_QMLTYPE"));

        // the settings open over the window, not in one of their own
        const qsizetype windows = QGuiApplication::topLevelWindows().size();
        QVERIFY(QMetaObject::invokeMethod(ask.get(), "settings"));
        QTRY_VERIFY(opened("SettingsDialog_QMLTYPE"));
        QCOMPARE(QGuiApplication::topLevelWindows().size(), windows);
        // asked for again, still the one
        QVERIFY(QMetaObject::invokeMethod(ask.get(), "settings"));
        Rig::settle();
        int open = 0;
        for (QObject *candidate : window->findChildren<QObject *>()) {
            open += QString::fromLatin1(candidate->metaObject()->className()).startsWith(QLatin1StringView("SettingsDialog_QMLTYPE"));
        }
        QCOMPARE(open, 1);
        QMetaObject::invokeMethod(opened("SettingsDialog_QMLTYPE"), "close");
        QTRY_VERIFY(!opened("SettingsDialog_QMLTYPE"));
    }

    void aQuitIsToldApartFromAClosedWindow()
    {
        Rig rig;
        // closing a window (cmd-w, its close button) is not quitting: the
        // main window hides on it and the app runs on
        QQuickWindow other;
        other.show();
        Rig::settle();
        other.close();
        Rig::settle();
        QVERIFY(!rig.app.isQuitting());
        // a quit, however it was asked for, comes to the app first; the main
        // window then lets itself be closed rather than hiding
        QSignalSpy quitting(&rig.app, &swiftify::AppController::quittingChanged);
        QEvent quit(QEvent::Quit);
        QCoreApplication::sendEvent(qApp, &quit);
        QVERIFY(rig.app.isQuitting());
        QCOMPARE(quitting.count(), 1);
    }

    void aNarrowWindowClosesItsRightPanels()
    {
        Rig rig;
        rig.settings.setTrayIcon(false);
        rig.settings.setPerformanceMode(true);
        QQmlComponent component(&rig.engine, QUrl(QStringLiteral("qrc:/qt/qml/Swiftify/qml/Main.qml")));
        std::unique_ptr<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *window = qobject_cast<QQuickWindow *>(object.get());
        QVERIFY(window);
        QCOMPARE(window->minimumWidth(), 526);
        QCOMPARE(window->minimumHeight(), 410);
        window->setWidth(1000);
        Rig::settle();
        QVERIFY(window->property("rightPanelFits").toBool());
        rig.player.setShowingLyrics(true);
        QVERIFY(rig.player.isShowingLyrics());
        // 980 - 232 sidebar - 320 inspector - 32 gutters = 396 points.
        window->setWidth(980);
        Rig::settle();
        QVERIFY(!rig.player.isShowingLyrics());
        QVERIFY(!rig.player.isShowingQueue());
        window->setWidth(526);
        rig.player.setShowingQueue(true);
        Rig::settle();
        QVERIFY(!rig.player.isShowingQueue());
        window->setWidth(1000);
        Rig::settle();
        QVERIFY(!rig.player.isShowingLyrics());
        QVERIFY(!rig.player.isShowingQueue());
    }

    void windowControlsOnRightMovesControlsAndInspector()
    {
        Rig rig;
        rig.settings.setTrayIcon(false);
        rig.settings.setPerformanceMode(true);
        rig.settings.setShowWindowControls(true);
        rig.settings.setWindowControlsOnRight(false);
        QQmlComponent component(&rig.engine, QUrl(QStringLiteral("qrc:/qt/qml/Swiftify/qml/Main.qml")));
        std::unique_ptr<QObject> object(component.create());
        QVERIFY2(object, qPrintable(component.errorString()));
        auto *window = qobject_cast<QQuickWindow *>(object.get());
        QVERIFY(window);
        window->setWidth(1280);
        auto *controls = window->findChild<QQuickItem *>(QStringLiteral("appWindowControls"));
        auto *inspector = window->findChild<QQuickItem *>(QStringLiteral("mainInspector"));
        auto *close = window->findChild<QQuickItem *>(QStringLiteral("closeWindowButton"));
        auto *minimize = window->findChild<QQuickItem *>(QStringLiteral("minimizeWindowButton"));
        QVERIFY(controls && inspector && close && minimize);
        Rig::settle();

        // Default: controls on left
        QCOMPARE(controls->x(), 12.0);
        QCOMPARE(inspector->property("y").toReal(), 8.0);
        QVERIFY(close->x() < minimize->x());

        // Toggle window controls to right
        rig.settings.setWindowControlsOnRight(true);
        Rig::settle();

        if (rig.app.isMacOS()) {
            // macOS uses native traffic lights, not the in-app controls.
            // Moving hidden controls must not move the inspector.
            QCOMPARE(inspector->property("y").toReal(), 8.0);
            QVERIFY(!controls->isVisible());
            return;
        }

        // Controls on right: x is window width - controls width - 12
        QCOMPARE(controls->x(), window->width() - controls->width() - 12.0);
        // Inspector moved down by 36: top margin 44 (8 + 36)
        QCOMPARE(inspector->property("y").toReal(), 44.0);
        // RightToLeft layout: minimize is on the left, close is on the right
        QVERIFY(minimize->x() < close->x());

        // Windows chooses between native and in-app title bars.
        const auto showControls = [&](bool show) {
            if (rig.app.isWindows()) {
                rig.settings.setNativeTitleBar(!show);
            } else {
                rig.settings.setShowWindowControls(show);
            }
        };
        showControls(false);
        Rig::settle();
        QVERIFY(!controls->isVisible());
        // Inspector returns to top margin 8
        QCOMPARE(inspector->property("y").toReal(), 8.0);

        // Verify SettingsPages Appearance toggle grays out when window deco is off
        QQmlComponent settingsComponent(&rig.engine, QUrl(QStringLiteral("qrc:/qt/qml/Swiftify/qml/settings/SettingsPages.qml")));
        std::unique_ptr<QObject> settingsObject(settingsComponent.create());
        QVERIFY2(settingsObject, qPrintable(settingsComponent.errorString()));
        settingsObject->setProperty("page", 3);
        Rig::settle();
        auto *switchItem = settingsObject->findChild<QQuickItem *>(QStringLiteral("windowControlsOnRightSwitch"));
        QVERIFY(switchItem);

        QCOMPARE(switchItem->isEnabled(), false);
        QVERIFY(switchItem->opacity() < 0.5);

        showControls(true);
        Rig::settle();
        QCOMPARE(switchItem->isEnabled(), true);
        QCOMPARE(switchItem->opacity(), 1.0);
    }
};

QTEST_MAIN(MainWindowTest)
#include "tst_mainwindow.moc"
