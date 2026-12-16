#pragma once

#include "engine/test_runner.h"

#include <QImage>
#include <QLabel>
#include <QPlainTextEdit>
#include <QWidget>

namespace wv {

class HudCanvasWidget : public QWidget {
    Q_OBJECT

public:
    explicit HudCanvasWidget(QWidget *parent = nullptr);

    void updateFrame(const QImage &frame, const HudEvent &hud);
    void clearFrame();

protected:
    void paintEvent(QPaintEvent *event) override;

private:
    QImage m_frame;
    HudEvent m_hud;
};

class HudPreviewWidget : public QWidget {
    Q_OBJECT

public:
    explicit HudPreviewWidget(QWidget *parent = nullptr);

    void updateFrame(const QImage &frame, const HudEvent &hud);
    void appendLog(const QString &stage, const QString &message);
    void updateTelemetry(const TelemetrySummary &telemetry);
    void clearAll();

public slots:
    void retranslateUi();

private:
    HudCanvasWidget *m_canvas = nullptr;
    QLabel *m_telemetryBar = nullptr;
    QLabel *m_logTitle = nullptr;
    QPlainTextEdit *m_logView = nullptr;
    TelemetrySummary m_lastTelemetry;
    bool m_hasTelemetry = false;
};

} // namespace wv
