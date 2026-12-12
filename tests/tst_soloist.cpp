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

#include "FakeCore.h"
#include "soloist/SoloistCore.h"
#include "soloist/SoloistSetup.h"

#include <QCoroTask>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QWebSocket>
#include <QWebSocketServer>

#include <cstdio>
#include <memory>

using namespace swiftify;
using namespace swiftify::testing;

namespace {

/// soloist's websocket, as far as the core uses it. it answers play as
/// soloist would, unless told to stay quiet.
class FakeSoloist : public QObject {
    Q_OBJECT

public:
    FakeSoloist()
        : m_server(QStringLiteral("fake soloist"), QWebSocketServer::NonSecureMode)
    {
        QVERIFY(m_server.listen(QHostAddress::LocalHost, 0));
        connect(&m_server, &QWebSocketServer::newConnection, this, [this] {
            m_client = m_server.nextPendingConnection();
            ++connections;
            connect(m_client, &QWebSocket::textMessageReceived, this, &FakeSoloist::received);
            send({{QStringLiteral("type"), QStringLiteral("auth_state")},
                  {QStringLiteral("logged_in"), loggedIn},
                  {QStringLiteral("is_active"), false},
                  {QStringLiteral("device_name"), QStringLiteral("Swiftify")}});
            // left repeating a song, as another app or an older swiftify can
            send({{QStringLiteral("type"), QStringLiteral("playback_state")},
                  {QStringLiteral("status"), QStringLiteral("idle")},
                  {QStringLiteral("options"), QJsonObject{{QStringLiteral("repeat"), QStringLiteral("track")}}}});
        });
    }

    quint16 port() const { return m_server.serverPort(); }

    /// closes the socket, as soloist does if its websocket falls over
    void dropClient() { m_client->close(); }

    void send(const QJsonObject &message)
    {
        m_client->sendTextMessage(QString::fromUtf8(QJsonDocument(message).toJson(QJsonDocument::Compact)));
    }

    void sendStatus(const QString &status)
    {
        send({{QStringLiteral("type"), QStringLiteral("playback_changed")}, {QStringLiteral("status"), status}});
    }

    void sendTrack(const QString &uri, qint64 durationMs, const QString &name = QStringLiteral("Song"))
    {
        const auto entity = [](const QString &entityUri, const QString &entityName) {
            return QJsonObject{{QStringLiteral("entity"), QJsonObject{
                {QStringLiteral("uri"), entityUri},
                {QStringLiteral("decorations"), QJsonObject{
                    {QStringLiteral("identity"), QJsonObject{{QStringLiteral("name"), entityName}}}}}}}};
        };
        send({{QStringLiteral("type"), QStringLiteral("track_changed")},
              {QStringLiteral("item"), QJsonObject{
                  {QStringLiteral("uri"), uri},
                  {QStringLiteral("decorations"), QJsonObject{
                      {QStringLiteral("identity"), QJsonObject{{QStringLiteral("name"), name}}},
                      {QStringLiteral("creators"), QJsonArray{entity(QStringLiteral("spotify:artist:art"), QStringLiteral("Artist"))}},
                      {QStringLiteral("parent"), entity(QStringLiteral("spotify:album:alb"), QStringLiteral("Album"))},
                      {QStringLiteral("visual_identity"), QJsonObject{{QStringLiteral("cover"), QJsonArray{
                          QJsonObject{{QStringLiteral("url"), QStringLiteral("https://i.scdn.co/image/large")},
                                      {QStringLiteral("size"), QStringLiteral("large")}}}}}},
                      {QStringLiteral("playback"), QJsonObject{{QStringLiteral("duration_ms"), durationMs}}}}}}}});
    }

    void sendPosition(qint64 positionMs, double speed = 1.0)
    {
        send({{QStringLiteral("type"), QStringLiteral("position_sync")},
              {QStringLiteral("position"), QJsonObject{{QStringLiteral("position_ms"), positionMs},
                                                       {QStringLiteral("timestamp_ms"), QDateTime::currentMSecsSinceEpoch()},
                                                       {QStringLiteral("speed"), speed}}}});
    }

    QStringList commandNames() const
    {
        QStringList names;
        for (const QJsonObject &command : commands) {
            names << command.value(QStringLiteral("command")).toString();
        }
        return names;
    }

    bool loggedIn = true;
    /// answers play with the song starting
    bool answerPlay = true;
    /// answers play with this error instead
    QString playError;
    /// plays to leave unanswered, as a soloist stuck loading would
    int ignorePlays = 0;
    int bufferBeforePlayingMs = 0;
    qint64 durationMs = 200'000;
    QList<QJsonObject> commands;
    int connections = 0;

private:
    void received(const QString &text)
    {
        const QJsonObject command = QJsonDocument::fromJson(text.toUtf8()).object();
        commands << command;
        if (command.value(QStringLiteral("command")) != QLatin1StringView("play")) {
            return;
        }
        if (!playError.isEmpty()) {
            send({{QStringLiteral("type"), QStringLiteral("error")}, {QStringLiteral("message"), playError}});
            return;
        }
        const QString uri = command.value(QStringLiteral("uri")).toString();
        if (!answerPlay || uri.isEmpty()) {
            return;
        }
        if (ignorePlays > 0) {
            --ignorePlays;
            return;
        }
        send({{QStringLiteral("type"), QStringLiteral("track_changed")},
              {QStringLiteral("item"), QJsonObject{
                  {QStringLiteral("uri"), uri},
                  {QStringLiteral("entity_type"), QStringLiteral("track")},
                  // as soloist 1.3.9 sends it
                  {QStringLiteral("decorations"), QJsonObject{
                      {QStringLiteral("identity"), QJsonObject{{QStringLiteral("name"), QStringLiteral("Song")}}},
                      {QStringLiteral("playback"), QJsonObject{{QStringLiteral("duration_ms"), durationMs}}}}}}}});
        if (bufferBeforePlayingMs > 0) {
            sendStatus(QStringLiteral("buffering"));
            sendPosition(0, 0.0);
            QTimer::singleShot(bufferBeforePlayingMs, this, [this] {
                sendStatus(QStringLiteral("playing"));
                sendPosition(0);
            });
        } else {
            sendStatus(QStringLiteral("playing"));
            sendPosition(0);
        }
    }

    QWebSocketServer m_server;
    QWebSocket *m_client = nullptr;
};

} // namespace

class TestSoloist : public QObject {
    Q_OBJECT

    /// waits for the end, taking it once: QTRY_VERIFY reads its condition again
    /// after it held, and taking the end consumes it
    bool waitForEnd(int timeoutMs = 5000)
    {
        bool ended = false;
        QElapsedTimer waited;
        waited.start();
        while (!(ended = m_core->takeEndOfTrack()) && waited.elapsed() < timeoutMs) {
            QTest::qWait(20);
        }
        return ended;
    }

private slots:
    void init()
    {
        m_dir = std::make_unique<QTemporaryDir>();
        QVERIFY(m_dir->isValid());
        m_program = QCoreApplication::applicationFilePath();
        qunsetenv("SOLOIST_API_KEY");
        qunsetenv("SWIFTIFY_SOLOIST");
        qunsetenv("FAKE_SOLOIST_EXPIRED");
        qunsetenv("FAKE_SOLOIST_LEGACY");
        qunsetenv("FAKE_SOLOIST_SETUP_FAIL");
        m_soloist = std::make_unique<FakeSoloist>();
        qputenv("FAKE_SOLOIST_PORT", QByteArray::number(m_soloist->port()));
        // no sink in the real sound server for a test
        qputenv("SWIFTIFY_SOLOIST_ROUTE", "off");
        m_fallback = std::make_unique<FakeCore>();
        m_core = std::make_unique<SoloistCore>(
            m_fallback.get(), SoloistConfig{m_program, QStringLiteral("key"), m_dir->filePath(QStringLiteral("data")),
                                           QStringLiteral("Swiftify"), false});
    }

    void cleanup()
    {
        m_core.reset();
        m_fallback.reset();
        m_soloist.reset();
        m_dir.reset();
        qunsetenv("FAKE_SOLOIST_PORT");
    }

    void librespotPlaysByDefaultWithoutStartingSoloist()
    {
        m_core.reset();
        m_core = std::make_unique<SoloistCore>(m_fallback.get(),
            SoloistConfig{m_program, QStringLiteral("key"), m_dir->filePath(QStringLiteral("data"))});
        auto task = m_core->playTrack(QStringLiteral("spotify:track:a"));
        const auto call = m_fallback->take(QStringLiteral("playTrack"));
        QVERIFY(call);
        call->succeed();
        QCoro::waitFor(task);
        QCOMPARE(m_soloist->connections, 0);
        m_fallback->position = 1234;
        m_fallback->duration = 90000;
        QCOMPARE(m_core->playbackPositionMs(), 1234u);
        QCOMPARE(m_core->playbackDurationMs(), 90000u);
        m_core->pause();
        QVERIFY(m_fallback->log.contains(QStringLiteral("pause")));
        m_core->setConnectDevice(true, QStringLiteral("Swiftify test"));
        QVERIFY(m_fallback->connectEnabled);
    }

    void refusedLibrespotKeyFallsBackAndStaysOnSoloist()
    {
        m_core.reset();
        m_core = std::make_unique<SoloistCore>(m_fallback.get(),
            SoloistConfig{m_program, QStringLiteral("key"), m_dir->filePath(QStringLiteral("data"))});
        auto task = m_core->playTrack(QStringLiteral("spotify:track:a"));
        const auto call = m_fallback->take(QStringLiteral("playTrack"));
        QVERIFY(call);
        call->fail(QString::fromLatin1(SWIFTIFY_CORE_AUDIO_KEY_REFUSED));
        QCoro::waitFor(task);
        QVERIFY(m_soloist->commandNames().contains(QStringLiteral("play")));
        QVERIFY(m_fallback->log.contains(QStringLiteral("pause")));
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:b")));
        QVERIFY(!m_fallback->take(QStringLiteral("playTrack")));
        m_core->reset();
        auto again = m_core->playTrack(QStringLiteral("spotify:track:c"));
        const auto primary = m_fallback->take(QStringLiteral("playTrack"));
        QVERIFY(primary);
        primary->succeed();
        QCoro::waitFor(again);
    }

    void preferringSoloistPlaysThroughItAndBackToLibrespotAgain()
    {
        m_core.reset();
        m_core = std::make_unique<SoloistCore>(m_fallback.get(),
            SoloistConfig{m_program, QStringLiteral("key"), m_dir->filePath(QStringLiteral("data"))});
        QSignalSpy backend(m_core.get(), &SoloistCore::backendChanged);
        QVERIFY(!m_core->usingSoloist());

        m_core->setPreferSoloist(true);
        QVERIFY(m_core->usingSoloist());
        QCOMPARE(backend.count(), 1);
        QVERIFY(m_fallback->log.contains(QStringLiteral("pause")));
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        QVERIFY(m_soloist->commandNames().contains(QStringLiteral("play")));
        QVERIFY(!m_fallback->take(QStringLiteral("playTrack")));
        // the same choice again changes nothing
        m_core->setPreferSoloist(true);
        QCOMPARE(backend.count(), 1);

        m_core->setPreferSoloist(false);
        QVERIFY(!m_core->usingSoloist());
        QCOMPARE(backend.count(), 2);
        auto task = m_core->playTrack(QStringLiteral("spotify:track:b"));
        const auto call = m_fallback->take(QStringLiteral("playTrack"));
        QVERIFY(call);
        call->succeed();
        QCoro::waitFor(task);
    }

    void preferredSoloistStaysAfterTheConfigurationIsReloaded()
    {
        m_core.reset();
        m_core = std::make_unique<SoloistCore>(m_fallback.get(),
            SoloistConfig{m_program, QStringLiteral("key"), m_dir->filePath(QStringLiteral("data"))});
        m_core->setPreferSoloist(true);
        qputenv("SWIFTIFY_SOLOIST", m_program.toUtf8());
        qputenv("SOLOIST_API_KEY", "key");
        m_core->reloadConfiguration();
        m_core->reset();
        QVERIFY(m_core->usingSoloist());
        m_core->setPreferSoloist(false);
        m_core->reset();
        QVERIFY(!m_core->usingSoloist());
    }

    void unrelatedLibrespotErrorsDoNotSwitchPlayers_data()
    {
        QTest::addColumn<QString>("message");
        QTest::newRow("network") << QStringLiteral("network unavailable");
        QTest::newRow("unavailable-track") << QString::fromLatin1(SWIFTIFY_CORE_UNAVAILABLE);
        QTest::newRow("superseded") << QString::fromLatin1(SWIFTIFY_CORE_SUPERSEDED);
    }

    void unrelatedLibrespotErrorsDoNotSwitchPlayers()
    {
        QFETCH(QString, message);
        m_core.reset();
        m_core = std::make_unique<SoloistCore>(m_fallback.get(),
            SoloistConfig{m_program, QStringLiteral("key"), m_dir->filePath(QStringLiteral("data"))});
        auto task = m_core->playTrack(QStringLiteral("spotify:track:a"));
        const auto call = m_fallback->take(QStringLiteral("playTrack"));
        QVERIFY(call);
        call->fail(message);
        bool failed = false;
        try {
            QCoro::waitFor(task);
        } catch (const SpotifyError &error) {
            failed = true;
            QCOMPARE(error.message(), message);
        }
        QVERIFY(failed);
        QCOMPARE(m_soloist->connections, 0);
    }

    void refusedCrossfadeFallsBackToSoloist()
    {
        m_core.reset();
        m_core = std::make_unique<SoloistCore>(m_fallback.get(),
            SoloistConfig{m_program, QStringLiteral("key"), m_dir->filePath(QStringLiteral("data"))});
        auto task = m_core->crossfadeTrack(QStringLiteral("spotify:track:a"), 2000);
        const auto call = m_fallback->take(QStringLiteral("crossfadeTrack"));
        QVERIFY(call);
        call->fail(QString::fromLatin1(SWIFTIFY_CORE_AUDIO_KEY_REFUSED));
        QCoro::waitFor(task);
        QVERIFY(m_soloist->commandNames().contains(QStringLiteral("play")));
    }

    void newCliReadsTheKeyFromStdin()
    {
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        QFile result(m_dir->filePath(QStringLiteral("data/key-source")));
        QVERIFY(result.open(QIODevice::ReadOnly));
        QCOMPARE(result.readAll(), QByteArray("stdin"));
    }

    void oldCliStillUsesItsKeyOption()
    {
        qputenv("FAKE_SOLOIST_LEGACY", "1");
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        QFile result(m_dir->filePath(QStringLiteral("data/key-source")));
        QVERIFY(result.open(QIODevice::ReadOnly));
        QCOMPARE(result.readAll(), QByteArray("option"));
    }

    void anEnvironmentKeyDoesNotReplaceTheStoredKey()
    {
        qputenv("SOLOIST_API_KEY", "key");
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        QVERIFY(!QFile::exists(m_dir->filePath(QStringLiteral("data/configured"))));
        QCOMPARE(m_soloist->connections, 1);
    }

    void expiryOnlyRequestsAnUpdateWhenItCanTakeEffect_data()
    {
        QTest::addColumn<bool>("pinned");
        QTest::newRow("managed") << false;
        QTest::newRow("explicit path") << true;
    }

    void expiryOnlyRequestsAnUpdateWhenItCanTakeEffect()
    {
        QFETCH(bool, pinned);
        if (pinned) qputenv("SWIFTIFY_SOLOIST", m_program.toUtf8());
        qputenv("FAKE_SOLOIST_EXPIRED", "1");
        QSignalSpy expired(m_core.get(), &SoloistCore::buildExpired);
        QVERIFY_EXCEPTION_THROWN(QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a"))), SpotifyError);
        QCOMPARE(expired.count(), pinned ? 0 : 1);
        QCOMPARE(m_soloist->connections, 0);
    }

    void failedSetupDoesNotRetryWithTheKeyOnTheCommandLine()
    {
        qputenv("FAKE_SOLOIST_SETUP_FAIL", "1");
        QVERIFY_EXCEPTION_THROWN(QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a"))), SpotifyError);
        QCOMPARE(m_soloist->connections, 0);
    }

    void playsASongThroughSoloist()
    {
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        const QStringList names = m_soloist->commandNames();
        const qsizetype play = names.indexOf(QStringLiteral("play"));
        QVERIFY(names.indexOf(QStringLiteral("activate")) >= 0 && names.indexOf(QStringLiteral("activate")) < play);
        QVERIFY(names.indexOf(QStringLiteral("set_volume")) >= 0 && names.indexOf(QStringLiteral("set_volume")) < play);
        QCOMPARE(m_soloist->commands.at(play).value(QStringLiteral("uri")).toString(), QStringLiteral("spotify:track:a"));
        // swiftify's queue decides what follows, so soloist's repeat goes off
        const qsizetype repeat = m_soloist->commandNames().indexOf(QStringLiteral("set_repeat_track"));
        QVERIFY(repeat >= 0);
        QCOMPARE(m_soloist->commands.at(repeat).value(QStringLiteral("enabled")).toBool(), false);
        QCOMPARE(m_core->playbackDurationMs(), 200'000u);
        QVERIFY(m_core->playbackPositionMs() < 1000);
        QVERIFY(!m_core->takeEndOfTrack());
        // nothing reached librespot
        QVERIFY(m_fallback->pending.isEmpty());

        // playing a new song does not reset soloist's volume
        m_soloist->commands.clear();
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:b")));
        QVERIFY(!m_soloist->commandNames().contains(QStringLiteral("set_volume")));
    }

    void anUnpairedSoloistSaysHowToPair()
    {
        m_soloist->loggedIn = false;
        try {
            QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
            QFAIL("played while unpaired");
        } catch (const SpotifyError &error) {
            QCOMPARE(error.kind(), SpotifyError::Kind::Session);
            QVERIFY(error.message().contains(QStringLiteral("Swiftify")));
        }
        QVERIFY(!m_soloist->commandNames().contains(QStringLiteral("play")));
    }

    void soloistsErrorFailsThePlay()
    {
        m_soloist->playError = QStringLiteral("track unavailable");
        try {
            QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
            QFAIL("played despite the error");
        } catch (const SpotifyError &error) {
            QCOMPARE(error.kind(), SpotifyError::Kind::Core);
            QVERIFY(error.message().contains(QStringLiteral("track unavailable")));
        }
    }

    void theEndOfASongIsReportedOnce()
    {
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        m_soloist->sendPosition(199'900);
        QTRY_VERIFY(m_core->playbackPositionMs() >= 199'800);
        QVERIFY(waitForEnd());
        QVERIFY(!m_core->takeEndOfTrack());
    }

    void theLastSecondIsNotCutOff()
    {
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        m_soloist->sendPosition(199'000);
        QTRY_VERIFY(m_core->playbackPositionMs() >= 199'000);
        QVERIFY(!m_core->takeEndOfTrack());
        QTest::qWait(500);
        QVERIFY(!m_core->takeEndOfTrack());
        QVERIFY(waitForEnd(2000));
    }

    void theClockStoppedToBufferAtTheEndWaitsForTheRest()
    {
        // what soloist 1.3.9 does about 0.8s from the end: the clock stops
        // while what follows loads, and the song plays on to its end
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        m_soloist->sendStatus(QStringLiteral("buffering"));
        m_soloist->sendPosition(199'230, 0.0);
        QTRY_VERIFY(m_core->playbackPositionMs() >= 199'230);
        QVERIFY(!m_core->takeEndOfTrack());
        // the time shown runs on to the end meanwhile
        QTRY_VERIFY(m_core->playbackPositionMs() >= 199'700);
        QVERIFY(waitForEnd(2000));
    }

    void autoplayTakingOverAtTheEndIsTheEnd()
    {
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        m_soloist->sendStatus(QStringLiteral("buffering"));
        m_soloist->sendPosition(199'230, 0.0);
        QTRY_VERIFY(m_core->playbackPositionMs() >= 199'230);
        m_soloist->sendTrack(QStringLiteral("spotify:track:autoplay"), 180'000);
        QVERIFY(waitForEnd());
    }

    void aSongPlayedFromElsewhereMidwayIsNotAnEnd()
    {
        // picked in the spotify app on a phone, halfway through
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        m_soloist->sendPosition(60'000);
        QTRY_VERIFY(m_core->playbackPositionMs() >= 60'000);
        m_soloist->sendTrack(QStringLiteral("spotify:track:other"), 180'000);
        QTest::qWait(200);
        QVERIFY(!m_core->takeEndOfTrack());
    }

    void aSongPickedElsewhereIsFollowed()
    {
        QSignalSpy started(m_core.get(), &PlaybackCore::remoteTrackStarted);
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        // swiftify's own play is nobody else's doing
        QCOMPARE(started.count(), 0);
        m_soloist->sendPosition(60'000);
        m_soloist->sendTrack(QStringLiteral("spotify:track:picked"), 180'000, QStringLiteral("Picked"));
        m_soloist->sendPosition(0);
        QTRY_COMPARE(started.count(), 1);
        const Song song = started.first().first().value<Song>();
        QCOMPARE(song.uri, QStringLiteral("spotify:track:picked"));
        QCOMPARE(song.name, QStringLiteral("Picked"));
        QCOMPARE(song.artists, QStringLiteral("Artist"));
        QCOMPARE(song.albumName, QStringLiteral("Album"));
        QCOMPARE(song.albumId, QStringLiteral("alb"));
        QCOMPARE(song.artworkUrl, QUrl(QStringLiteral("https://i.scdn.co/image/large")));
        QCOMPARE(song.durationMs, 180'000);
        QCOMPARE(m_core->playbackDurationMs(), 180'000u);
        // its end is soloist's business: it goes on by its own queue
        m_soloist->sendPosition(179'990);
        QTest::qWait(150);
        QVERIFY(!m_core->takeEndOfTrack());
        // and the skips go to soloist
        QVERIFY(m_core->skipRemote(true));
        QTRY_VERIFY(m_soloist->commandNames().contains(QStringLiteral("skip_next")));
        // until swiftify plays something itself
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:b")));
        QVERIFY(!m_core->skipRemote(true));
    }

    void aPauseElsewhereIsReported()
    {
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        QSignalSpy playing(m_core.get(), &PlaybackCore::remotePlayingChanged);
        m_soloist->sendStatus(QStringLiteral("paused"));
        QTRY_COMPARE(playing.count(), 1);
        QCOMPARE(playing.last().first().toBool(), false);
        m_soloist->sendStatus(QStringLiteral("playing"));
        QTRY_COMPARE(playing.count(), 2);
        QCOMPARE(playing.last().first().toBool(), true);
    }

    void aSongLeftLoadingIsAskedForAgain()
    {
        m_soloist->ignorePlays = 1;
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        QCOMPARE(m_soloist->commandNames().count(QStringLiteral("play")), 2);
    }

    void aSongAlreadyBufferingIsNotRestarted()
    {
        // A slow but acknowledged stream must not be loaded a second time
        // by the recovery intended for an ignored play command.
        m_soloist->bufferBeforePlayingMs = 5'500;
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        QCOMPARE(m_soloist->commandNames().count(QStringLiteral("play")), 1);
    }

    void staleBufferingDoesNotAcknowledgeAReplay()
    {
        const QString uri = QStringLiteral("spotify:track:a");
        QCoro::waitFor(m_core->playTrack(uri));
        QSignalSpy state(m_core.get(), &SoloistCore::stateChanged);
        m_soloist->sendStatus(QStringLiteral("buffering"));
        QTRY_VERIFY(!state.isEmpty());
        m_soloist->ignorePlays = 1;
        QCoro::waitFor(m_core->playTrack(uri));
        QCOMPARE(m_soloist->commandNames().count(QStringLiteral("play")), 3);
    }

    void aSongStartedOverAfterBufferingHasEnded()
    {
        // the tick missed the stopped clock, and the song started over
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        m_soloist->sendPosition(198'500, 0.0);
        QTRY_VERIFY(m_core->playbackPositionMs() >= 198'000);
        m_soloist->sendPosition(1);
        QTRY_COMPARE(m_core->playbackPositionMs(), 200'000u);
        QVERIFY(m_core->takeEndOfTrack());
    }

    void aSongStartedOverByRepeatHasEnded()
    {
        // the tick missed the last moments, and soloist already started over
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        m_soloist->sendPosition(199'800);
        QTRY_VERIFY(m_core->playbackPositionMs() >= 199'700);
        m_soloist->sendPosition(0);
        QTRY_COMPARE(m_core->playbackPositionMs(), 200'000u);
        QVERIFY(m_core->takeEndOfTrack());
    }

    void unrelatedEventsDoNotConfirmAReplay()
    {
        const QString uri = QStringLiteral("spotify:track:a");
        QCoro::waitFor(m_core->playTrack(uri));
        m_soloist->answerPlay = false;
        auto replay = m_core->playTrack(uri);
        QTRY_COMPARE(m_soloist->commandNames().count(QStringLiteral("play")), 2);
        m_soloist->send({{QStringLiteral("type"), QStringLiteral("command_result")},
                         {QStringLiteral("command"), QStringLiteral("play")}});
        m_soloist->send({{QStringLiteral("type"), QStringLiteral("volume_changed")}, {QStringLiteral("volume"), 44}});
        QTRY_COMPARE(m_core->volume(), 0.44f);
        QVERIFY(!replay.isReady());
        m_soloist->sendPosition(0);
        QCoro::waitFor(replay);
    }

    void logoutInterruptsALoad()
    {
        m_soloist->answerPlay = false;
        auto task = m_core->playTrack(QStringLiteral("spotify:track:a"));
        QTRY_VERIFY(m_soloist->commandNames().contains(QStringLiteral("play")));
        m_soloist->send({{QStringLiteral("type"), QStringLiteral("auth_state")}, {QStringLiteral("logged_in"), false}});
        QTRY_VERIFY_WITH_TIMEOUT(task.isReady(), 1000);
        try {
            QCoro::waitFor(task);
            QFAIL("played after logout");
        } catch (const SpotifyError &error) {
            QCOMPARE(error.kind(), SpotifyError::Kind::Session);
        }
        QVERIFY_EXCEPTION_THROWN(m_core->play(), SpotifyError);
    }

    void stopCancelsPendingPlaybackAndClearsTheClock()
    {
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        m_soloist->answerPlay = false;
        auto task = m_core->playTrack(QStringLiteral("spotify:track:b"));
        QTRY_COMPARE(m_soloist->commandNames().count(QStringLiteral("play")), 2);
        m_core->stopDaemon();
        QTRY_VERIFY_WITH_TIMEOUT(task.isReady(), 1000);
        QVERIFY_EXCEPTION_THROWN(QCoro::waitFor(task), Cancelled);
        QCOMPARE(m_core->playbackPositionMs(), 0u);
        QCOMPARE(m_core->playbackDurationMs(), 0u);
    }

    void aNewerPlaySupersedesAnOlderOne()
    {
        m_soloist->answerPlay = false;
        auto first = m_core->playTrack(QStringLiteral("spotify:track:a"));
        QTRY_VERIFY(m_soloist->commandNames().contains(QStringLiteral("play")));
        m_soloist->answerPlay = true;
        auto second = m_core->playTrack(QStringLiteral("spotify:track:b"));
        QCoro::waitFor(second);
        try {
            QCoro::waitFor(first);
            QFAIL("the older play finished");
        } catch (const SpotifyError &error) {
            QCOMPARE(error.kind(), SpotifyError::Kind::Superseded);
        }
    }

    void aDroppedSocketIsOpenedAgain()
    {
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        QCOMPARE(m_soloist->connections, 1);
        m_soloist->dropClient();
        QTRY_COMPARE(m_soloist->connections, 2);
        m_soloist->commands.clear();
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:b")));
        QVERIFY(m_soloist->commandNames().contains(QStringLiteral("play")));
    }

    void detectsSoloistAndApiKey()
    {
        qputenv("SWIFTIFY_SOLOIST", m_program.toUtf8());
        qputenv("SOLOIST_API_KEY", "test-api-key");
        const auto detected = SoloistCore::configured();
        QCOMPARE(detected.program, m_program);
        QCOMPARE(detected.apiKey, QStringLiteral("test-api-key"));
        qunsetenv("SWIFTIFY_SOLOIST");
        qunsetenv("SOLOIST_API_KEY");
    }

    void soloistArchivesMatchEachPlatform()
    {
        using soloist::archiveUrl;
        const QString base = QStringLiteral("https://soloist-builds.spotifycdn.com/");
        QCOMPARE(archiveUrl(u"linux", u"x86_64"), base + QStringLiteral("soloist_release_x86_64.tar.gz"));
        QCOMPARE(archiveUrl(u"linux", u"aarch64"), base + QStringLiteral("soloist_release_arm64.tar.gz"));
        QCOMPARE(archiveUrl(u"linux", u"armv7l"), base + QStringLiteral("soloist_release_arm32.tar.gz"));
        QCOMPARE(archiveUrl(u"macos", u"arm64"), base + QStringLiteral("soloist_release_osx_arm64.tar.gz"));
        QCOMPARE(archiveUrl(u"windows", u"x86_64"), base + QStringLiteral("soloist_release_windows_x86_64.zip"));
        QCOMPARE(archiveUrl(u"windows", u"AMD64"), base + QStringLiteral("soloist_release_windows_x86_64.zip"));
        // spotify has no intel mac or windows arm build
        QVERIFY(archiveUrl(u"macos", u"x86_64").isEmpty());
        QVERIFY(archiveUrl(u"windows", u"arm64").isEmpty());
        QVERIFY(archiveUrl(u"freebsd", u"x86_64").isEmpty());
    }

    void apiKeyIsWrittenAndReadBack()
    {
        const QString path = m_dir->filePath(QStringLiteral("config/soloist/api-key"));
        qunsetenv("SOLOIST_API_KEY");
        QString error;
        QVERIFY2(soloist::writeApiKey(QStringLiteral(" secret-key \n"), &error, path), qPrintable(error));
        QCOMPARE(soloist::readApiKey(path), QStringLiteral("secret-key"));
#ifndef Q_OS_WIN
        const auto others = QFileDevice::ReadGroup | QFileDevice::WriteGroup | QFileDevice::ExeGroup
            | QFileDevice::ReadOther | QFileDevice::WriteOther | QFileDevice::ExeOther;
        QVERIFY(!(QFile::permissions(path) & others));
#endif
    }

    void replaceOnlyWithACompleteBuild()
    {
        const QString binary = m_dir->filePath(QStringLiteral("old"));
        const QString candidate = m_dir->filePath(QStringLiteral("new"));
        QFile old(binary);
        QVERIFY(old.open(QIODevice::WriteOnly));
        old.write("working");
        old.close();
        QVERIFY(!soloist::replaceProgram(candidate, binary));
        QFile next(candidate);
        QVERIFY(next.open(QIODevice::WriteOnly));
        next.close();
        QVERIFY(!soloist::replaceProgram(candidate, binary));
        QVERIFY(old.open(QIODevice::ReadOnly));
        QCOMPARE(old.readAll(), QByteArray("working"));
        old.close();
        const QByteArray bytes(600000, 'x');
        QVERIFY(next.open(QIODevice::WriteOnly));
        QCOMPARE(next.write(bytes), bytes.size());
        next.close();
        QVERIFY(soloist::replaceProgram(candidate, binary));
        QVERIFY(old.open(QIODevice::ReadOnly));
        QCOMPARE(old.readAll(), bytes);
    }

    void refreshUsesTheBuildDateForLateDownloads()
    {
        const auto buildDate = QDateTime::fromSecsSinceEpoch(1797012125);
        soloist::InstallMetadata metadata;
        metadata.valid = true;
        metadata.installedAt = buildDate.addDays(70);
        metadata.version = QStringLiteral("soloist 2.0.0.24 build 1797012125 (20261211) (g9ed23c064a) (windows/x86_64)");
        QVERIFY(!soloist::needsRefresh(metadata, buildDate.addDays(79)));
        QVERIFY(soloist::needsRefresh(metadata, buildDate.addDays(80)));
        metadata.version = QStringLiteral("legacy build");
        QVERIFY(!soloist::needsRefresh(metadata, buildDate.addDays(80)));
    }

    void refreshIsDueBeforeTheBuildExpires()
    {
        const QDateTime now = QDateTime::currentDateTime();
        soloist::InstallMetadata metadata;
        metadata.valid = true;
        metadata.installedAt = now.addDays(-81);
        QVERIFY(soloist::needsRefresh(metadata, now));
        metadata.installedAt = now.addDays(-10);
        QVERIFY(!soloist::needsRefresh(metadata, now));
        // a soloist installed by hand has no metadata, and is left alone
        QVERIFY(!soloist::needsRefresh({}, now));
    }

    void settingVolumeSendsSetVolumeToSoloist()
    {
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        m_soloist->commands.clear();
        m_core->setVolume(0.42f);
        QTRY_VERIFY(m_soloist->commandNames().contains(QStringLiteral("set_volume")));
        QCOMPARE(m_soloist->commands.last().value(QStringLiteral("volume")).toInt(), 42);

        m_core->setVolume(0.85f);
        QTRY_COMPARE(m_soloist->commands.last().value(QStringLiteral("volume")).toInt(), 85);
    }

    void remoteVolumeChangeUpdatesCoreVolume()
    {
        QCoro::waitFor(m_core->playTrack(QStringLiteral("spotify:track:a")));
        QSignalSpy spy(m_core.get(), &PlaybackCore::remoteVolumeChanged);
        m_soloist->send({{QStringLiteral("type"), QStringLiteral("volume_changed")},
                         {QStringLiteral("volume"), 63}});
        QTRY_COMPARE(spy.count(), 1);
        QCOMPARE(m_core->volume(), 0.63f);
    }

    void spectrumLevelsNeedARoute()
    {
        // without a pipewire route the analyser never hears soloist's audio
        m_fallback->musicLevels = true;
        float levels[48]{};
        QCOMPARE(m_core->spectrumLevels(levels, 48), 0);
    }

private:
    std::unique_ptr<QTemporaryDir> m_dir;
    QString m_program;
    std::unique_ptr<FakeSoloist> m_soloist;
    std::unique_ptr<FakeCore> m_fallback;
    std::unique_ptr<SoloistCore> m_core;
};

// Run the test binary itself as the CLI so Windows and Unix exercise the
// same startup, stdin and shutdown paths without a shell or helper utilities.
int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QStandardPaths::setTestModeEnabled(true);
    const QByteArray port = qgetenv("FAKE_SOLOIST_PORT");
    if (port.isEmpty()) {
        TestSoloist test;
        return QTest::qExec(&test, argc, argv);
    }
    const QStringList args = app.arguments();
    if (args.value(1) == QStringLiteral("--help")) {
        if (qEnvironmentVariableIsSet("FAKE_SOLOIST_EXPIRED")) return 10;
        puts(qEnvironmentVariableIsSet("FAKE_SOLOIST_LEGACY") ? "--pipewire-device" : "setup-api-key --audio-device");
        return 0;
    }
    const QString dir = args.value(args.indexOf(QStringLiteral("--data-dir")) + 1);
    if (args.value(1) == QStringLiteral("setup-api-key")) {
        if (qEnvironmentVariableIsSet("FAKE_SOLOIST_SETUP_FAIL")) return 1;
        QFile input;
        if (!input.open(stdin, QIODevice::ReadOnly) || input.readLine().trimmed() != "key") return 2;
        QFile marker(dir + QStringLiteral("/configured"));
        return marker.open(QIODevice::WriteOnly) ? 0 : 3;
    }
    const bool option = args.contains(QStringLiteral("--api-key"));
    if (!option && (!QFile::exists(dir + QStringLiteral("/configured")) || args.contains(QStringLiteral("key")))) return 4;
    QFile result(dir + QStringLiteral("/key-source"));
    if (!result.open(QIODevice::WriteOnly)) return 5;
    result.write(option ? "option" : "stdin");
    result.close();
    QFile file(dir + QStringLiteral("/ws.port"));
    if (!file.open(QIODevice::WriteOnly)) return 6;
    file.write(port);
    file.close();
    return app.exec();
}
#include "tst_soloist.moc"
