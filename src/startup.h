#pragma once

#include <QLockFile>
#include <QString>

// What main() does before the window opens, kept here so it can be tested.
namespace Startup {

// Creates the state folder (settings, outbox, attachments) and makes it
// private (0700), whatever the umask and the home folder's permissions.
bool prepareStateDir(const QString &dir, QString *why);

enum class Lock { Taken, Running, Failed };
// Taken: this is the only window. Running: another window holds the lock.
// Failed: the lock couldn't be made (why says so): not "already running".
Lock takeLock(QLockFile &lock, int timeoutMs, QString *why);

}  // namespace Startup
