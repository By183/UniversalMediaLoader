#ifndef MAINPANEL_H
#define MAINPANEL_H

#include <QWidget>
#include <QLineEdit>
#include <QPushButton>
#include <QComboBox>
#include <QProgressBar>
#include <QLabel>
#include <QPlainTextEdit>
#include <QCheckBox>
#include "ProgressParser.h"
#include "CommandBuilder.h"

class MainPanel : public QWidget {
    Q_OBJECT

public:
    explicit MainPanel(QWidget *parent = nullptr);

    QString urlText() const;
    void setUrlText(const QString &url);
    QString customNameText() const;
    QString selectedQuality() const;
    void setSelectedQuality(const QString &quality);
    QString timeStartText() const;
    QString timeEndText() const;
    bool isCropChecked() const { return m_cropCheckBox && m_cropCheckBox->isChecked(); }
    void setCropTime(const QString &start, const QString &end);

    void setStatus(const QString &status);
    void setProgress(int percent, bool isIndeterminate = false);
    void appendLog(const QString &message);
    void clearLog();
    void setGuiDownloadingState(bool downloading);
    void setUpdatingEngineState(bool updating);
    void setCancellingState(bool cancelling);
    void setPausedState(bool isPaused);
    void parseAndSetTimestampFromUrl(const QString &url);

    QPushButton* pasteButton() const { return m_pasteBtn; }
    QPushButton* resetCropButton() const { return m_resetCropBtn; }
    QPushButton* downloadButton() const { return m_downloadBtn; }
    QPushButton* audioOnlyButton() const { return m_audioOnlyBtn; }
    QPushButton* thumbnailButton() const { return m_thumbnailBtn; }
    QPushButton* pauseButton() const { return m_pauseBtn; }
    QPushButton* cancelButton() const { return m_cancelBtn; }
    QComboBox* qualityCombo() const { return m_qualityCombo; }

signals:
    void downloadRequested(DownloadMode mode);
    void pauseRequested();
    void cancelRequested();
    void qualityChanged(const QString &quality);

private slots:
    void onPasteClicked();
    void onResetCropClicked();
    void onCropToggled(bool checked);

private:
    void updateActionButtonsState();

    QLineEdit *m_urlInput;
    QPushButton *m_pasteBtn;
    QLineEdit *m_nameInput;
    QComboBox *m_qualityCombo;
    QPushButton *m_thumbnailBtn;
    QCheckBox *m_cropCheckBox;
    QWidget *m_cropContainer;
    QLineEdit *m_timeStartInput;
    QLineEdit *m_timeEndInput;
    QPushButton *m_resetCropBtn;
    QPushButton *m_audioOnlyBtn;
    QPushButton *m_downloadBtn;
    QPushButton *m_pauseBtn;
    QPushButton *m_cancelBtn;
    QProgressBar *m_progressBar;
    QLabel *m_statusLabel;
    QPlainTextEdit *m_logEdit;
    bool m_isDownloading;
    bool m_isUpdatingEngine;
    bool m_isCancelling;
    QString m_autoFilledStart;
    bool m_startIsAutoFilled;
    bool m_isSettingAutoStart;
};

#endif // MAINPANEL_H
