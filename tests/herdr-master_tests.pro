QT += core gui qml quick quickcontrols2 network testlib dbus concurrent
CONFIG += c++17 testcase
TARGET = herdr-master_tests
TEMPLATE = app

INCLUDEPATH += ../src

HEADERS += ../src/backend.h ../src/cardmodel.h ../src/herdrlink.h ../src/outbox.h \
           ../src/protocol.h ../src/models.h ../src/sessions.h ../src/workspaces.h ../src/background.h ../src/herdrrun.h ../src/sectionmodel.h ../src/links.h ../src/opener.h ../src/labels.h ../src/masterreply.h ../src/masterkeeper.h ../src/notifier.h ../src/locks.h ../src/updater.h ../src/agentscreens.h ../src/costs.h ../src/away.h ../src/tailscalecheck.h ../src/phoneauth.h ../src/phoneapi.h ../src/phoneserver.h ../src/phone.h ../src/stories.h ../src/team.h ../src/techwatch.h ../src/researchrun.h ../src/scout.h ../src/setup.h ../src/decisions.h ../src/activelinks.h ../src/weekly.h ../src/projects.h ../src/hqclient.h ../src/startup.h ../src/releases.h ../src/theme.h ../src/translator.h
SOURCES += herdr-master_tests.cpp ../src/backend.cpp ../src/cardmodel.cpp ../src/herdrlink.cpp \
           ../src/outbox.cpp ../src/protocol.cpp ../src/models.cpp ../src/sessions.cpp ../src/workspaces.cpp ../src/background.cpp ../src/herdrrun.cpp ../src/sectionmodel.cpp ../src/links.cpp ../src/opener.cpp ../src/labels.cpp ../src/masterreply.cpp ../src/masterkeeper.cpp ../src/notifier.cpp ../src/locks.cpp ../src/updater.cpp ../src/agentscreens.cpp ../src/costs.cpp ../src/away.cpp ../src/tailscalecheck.cpp ../src/phoneauth.cpp ../src/phoneapi.cpp ../src/phoneserver.cpp ../src/phone.cpp ../src/stories.cpp ../src/team.cpp ../src/techwatch.cpp ../src/researchrun.cpp ../src/scout.cpp ../src/setup.cpp ../src/decisions.cpp ../src/activelinks.cpp ../src/weekly.cpp ../src/releases.cpp ../src/projects.cpp ../src/hqclient.cpp ../src/startup.cpp ../src/theme.cpp ../src/translator.cpp

# Phone access (v0.10) needs Qt HTTP Server; without it the app builds and
# says in Settings → Phone what to install.
qtHaveModule(httpserver) {
    QT += httpserver
    DEFINES += HAVE_HTTPSERVER
}
RESOURCES += ../src/phone/phone.qrc
DEFINES += SRCDIR=\\\"$$PWD\\\"
