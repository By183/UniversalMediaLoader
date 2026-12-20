#ifndef UML_TEST_HELPERS_H
#define UML_TEST_HELPERS_H

#include <QByteArray>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QFileInfo>
#include <QString>
#include <QThread>
#include <exception>
#include <iostream>
#include <string>

// Always-on assertion for tests: plain <cassert> assert() is compiled out in Release builds
// (NDEBUG), which would silently turn the test suite into a no-op there.
class TestFailure : public std::exception {
public:
    explicit TestFailure(std::string message) : m_message(std::move(message)) {}
    const char *what() const noexcept override { return m_message.c_str(); }

private:
    std::string m_message;
};

#define TEST_ASSERT(cond, message)                                                          \
    do {                                                                                    \
        if (!(cond)) {                                                                      \
            throw TestFailure(std::string(__FILE__) + ":" + std::to_string(__LINE__) +      \
                              ": " + std::string(message) + " [condition: " #cond "]");     \
        }                                                                                   \
    } while (false)

inline bool writeTestFile(const QString &path, const QByteArray &content) {
    QFile file(path);
    if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    const bool ok = (file.write(content) == content.size());
    file.close();
    return ok;
}

inline bool setTestFileModified(const QString &path, const QDateTime &when) {
    QFile file(path);
    if (!file.open(QIODevice::ReadWrite)) {
        return false;
    }
    const bool ok = file.setFileTime(when, QFileDevice::FileModificationTime);
    file.close();
    return ok;
}

inline QByteArray readTestFile(const QString &path) {
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        return {};
    }
    return file.readAll();
}

// Pumps the event loop until predicate() becomes true or timeoutMs elapses
template <typename Predicate>
inline bool waitUntil(Predicate predicate, int timeoutMs = 10000) {
    QElapsedTimer timer;
    timer.start();
    while (!predicate()) {
        if (timer.elapsed() > timeoutMs) {
            return false;
        }
        QCoreApplication::processEvents(QEventLoop::AllEvents, 20);
        QThread::msleep(5);
    }
    return true;
}

#endif // UML_TEST_HELPERS_H
