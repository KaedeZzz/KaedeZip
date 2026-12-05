#pragma once

#include "core/ZipArchive.h"

#include <QMainWindow>
#include <QString>

#include <atomic>
#include <filesystem>
#include <functional>
#include <vector>

class QAction;
class QLabel;
class QLineEdit;
class QProgressBar;
class QPushButton;
class QTableWidget;
class QThread;

namespace kaedezip {

class MainWindow : public QMainWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget* parent = nullptr);
    ~MainWindow() override;

    void openArchive(const QString& filePath);

protected:
    void dragEnterEvent(QDragEnterEvent* event) override;
    void dropEvent(QDropEvent* event) override;
    void closeEvent(QCloseEvent* event) override;

private slots:
    void onNewArchive();
    void onOpenArchive();
    void onAddFiles();
    void onAddFolder();
    void onExtract();
    void onDeleteSelected();
    void onTestArchive();
    void onNavigateUp();
    void onTableDoubleClicked(int row, int column);
    void onFilterChanged(const QString& text);
    void onCancelTask();

private:
    void setupUi();
    void refreshEntries();
    void populateTable();
    void setBusy(bool busy, const QString& message = {});
    void updateWindowTitle();
    void updateSummary();

    std::vector<uint64_t> collectSelectedIndices() const;
    bool hasEncryptedEntries(const std::vector<uint64_t>& indices) const;
    bool promptPassword(const QString& title, const QString& label, std::string& outPassword);
    bool promptCreateOptions(std::string& outPassword, int& outLevel);

    void runAsyncTask(const QString& startMessage,
                      std::function<void(ProgressCallback)> task,
                      std::function<void()> onSuccess);

    // Current archive state
    std::filesystem::path currentZipPath_;
    std::vector<ZipEntry> allEntries_;
    QString currentSubDir_;  // "" at root, or "a/b/"

    // Background task state
    QThread* workerThread_ = nullptr;
    std::atomic<bool> cancelRequested_{false};
    bool isBusy_ = false;

    // UI elements
    QAction* actNew_ = nullptr;
    QAction* actOpen_ = nullptr;
    QAction* actAddFiles_ = nullptr;
    QAction* actAddFolder_ = nullptr;
    QAction* actExtract_ = nullptr;
    QAction* actDelete_ = nullptr;
    QAction* actTest_ = nullptr;

    QPushButton* btnUp_ = nullptr;
    QLineEdit* pathEdit_ = nullptr;
    QLineEdit* filterEdit_ = nullptr;
    QTableWidget* table_ = nullptr;

    QLabel* statusSummaryLabel_ = nullptr;
    QProgressBar* progressBar_ = nullptr;
    QPushButton* btnCancel_ = nullptr;
};

}  // namespace minizip
