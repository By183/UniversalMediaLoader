// Deterministic unit test for CommandBuilder arguments required by Fix 1 (--encoding utf-8).

#include <QCoreApplication>
#include <QTemporaryDir>
#include <iostream>
#include "CommandBuilder.h"
#include "test_helpers.h"

namespace {

void checkEncodingArgs(DownloadMode mode, const char *modeName, const QString &outDir) {
    const QStringList args = CommandBuilder::buildCommand(
        "https://example.com/v", "360p", mode, outDir, "", "", "");
    const int idx = args.indexOf("--encoding");
    TEST_ASSERT(idx >= 0, std::string("--encoding missing for mode ") + modeName);
    TEST_ASSERT(idx + 1 < args.size(), std::string("--encoding has no value for mode ") + modeName);
    TEST_ASSERT(args[idx + 1] == "utf-8",
                std::string("--encoding value is not utf-8 for mode ") + modeName +
                ": got " + args[idx + 1].toStdString());
}

} // namespace

int main(int argc, char *argv[]) {
    QCoreApplication app(argc, argv);
    try {
        QTemporaryDir tempDir;
        TEST_ASSERT(tempDir.isValid(), "temp dir");

        checkEncodingArgs(DownloadMode::Video, "Video", tempDir.path());
        checkEncodingArgs(DownloadMode::Audio, "Audio", tempDir.path());
        checkEncodingArgs(DownloadMode::Thumbnail, "Thumbnail", tempDir.path());

        std::cout << "COMMAND BUILDER ARGS TEST PASSED" << std::endl;
        return 0;
    } catch (const TestFailure &failure) {
        std::cerr << "FAIL: " << failure.what() << std::endl;
        return 1;
    }
}
