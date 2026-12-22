#include "startup.h"

#include <QCoreApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>

namespace Startup {

bool prepareStateDir(const QString &dir, QString *why) {
    if (!QDir().mkpath(dir)) {
        if (why)
            *why = QCoreApplication::translate("Startup", "Can't create %1").arg(dir);
        return false;
    }
    if (!QFile::setPermissions(dir, QFile::ReadOwner | QFile::WriteOwner | QFile::ExeOwner
                                        | QFile::ReadUser | QFile::WriteUser | QFile::ExeUser)) {
        if (why)
            *why = QCoreApplication::translate("Startup", "Can't make %1 private (mode 700)").arg(dir);
        return false;
    }
    return true;
}

Lock takeLock(QLockFile &lock, int timeoutMs, QString *why) {
    if (lock.tryLock(timeoutMs))
        return Lock::Taken;
    switch (lock.error()) {
    case QLockFile::LockFailedError:
        return Lock::Running;
    case QLockFile::PermissionError:
        if (why)
            *why = QCoreApplication::translate("Startup", "Can't create the lock file %1: permission denied")
                       .arg(lock.fileName());
        return Lock::Failed;
    default:
        if (why)
            *why = QCoreApplication::translate("Startup", "Can't create the lock file %1").arg(lock.fileName());
        return Lock::Failed;
    }
}

}  // namespace Startup
