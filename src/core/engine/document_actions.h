#pragma once

#include "engine/step_executor.h"

#include <QString>

namespace wv {

// Registers office/document roundtrip & file export actions:
//   save_document_to_task_dir, close_and_reopen_document,
//   assert_document_contains_token, export_secondary_format, assert_file_nonempty.
class DocumentActions {
public:
    static void registerActions(StepExecutor &executor);

    // Extracts plain UTF-8 text from .docx/.xlsx/.pptx/.odt/.rtf/.txt/.md/.html/.csv/.xml.
    // Returns false with reasonCodeOut="DOCUMENT_READBACK_UNSUPPORTED" or "DOCUMENT_PARSE_FAILED"
    // if format cannot be decoded reliably.
    static bool extractDocumentText(const QString &filePath,
                                    QString *textOut,
                                    QString *reasonCodeOut = nullptr,
                                    QString *errorOut = nullptr);

    // Safely resolves filename under baseDir, rejecting path traversal or absolute escapes.
    static bool resolveSafeTaskFile(const QString &baseDir,
                                    const QString &filename,
                                    QString *resolvedOut,
                                    QString *errorOut = nullptr);

    static QString toWineWindowsPath(const QString &posixPath);
};

} // namespace wv
