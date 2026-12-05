#include "ui/MainWindow.h"

#include <QApplication>
#include <QCloseEvent>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenuBar>
#include <QMessageBox>
#include <QMimeData>
#include <QProgressBar>
#include <QPushButton>
#include <QStatusBar>
#include <QStyle>
#include <QTableWidget>
#include <QThread>
#include <QToolBar>
#include <QUrl>
#include <QVBoxLayout>

#include <algorithm>
#include <map>
#include <set>

namespace kaedezip {

namespace fs = std::filesystem;

namespace {

constexpr int kRoleIsDir = Qt::UserRole + 1;
constexpr int kRoleFullPath = Qt::UserRole + 2;
constexpr int kRoleEntryIndex = Qt::UserRole + 3;
constexpr int kRoleSortValue = Qt::UserRole + 4;

class SortableTableItem : public QTableWidgetItem {
public:
    using QTableWidgetItem::QTableWidgetItem;

    bool operator<(const QTableWidgetItem& other) const override {
        const QVariant a = data(kRoleSortValue);
        const QVariant b = other.data(kRoleSortValue);
        if (a.isValid() && b.isValid()) {
            if (a.typeId() == QMetaType::QString && b.typeId() == QMetaType::QString) {
                return a.toString().compare(b.toString(), Qt::CaseInsensitive) < 0;
            }
            return a.toDouble() < b.toDouble();
        }
        return QTableWidgetItem::operator<(other);
    }
};

QString formatSize(uint64_t bytes) {
    static constexpr const char* kUnits[] = {"B", "KB", "MB", "GB", "TB"};
    double val = static_cast<double>(bytes);
    int unit = 0;
    while (val >= 1024.0 && unit < 4) {
        val /= 1024.0;
        ++unit;
    }
    if (unit == 0) {
        return QString("%1 B").arg(bytes);
    }
    return QString("%1 %2").arg(QString::number(val, 'f', 1), kUnits[unit]);
}

fs::path qstringToPath(const QString& s) {
    const QByteArray utf8 = s.toUtf8();
    return fs::path(std::u8string(reinterpret_cast<const char8_t*>(utf8.constData()),
                                  static_cast<size_t>(utf8.size())));
}

QString pathToQString(const fs::path& p) {
    const auto u8 = p.u8string();
    return QString::fromUtf8(reinterpret_cast<const char*>(u8.data()), static_cast<qsizetype>(u8.size()));
}

}  // namespace

MainWindow::MainWindow(QWidget* parent)
    : QMainWindow(parent) {
    setupUi();
    setAcceptDrops(true);
    resize(960, 620);
    updateWindowTitle();
    updateSummary();
}

MainWindow::~MainWindow() {
    if (workerThread_) {
        cancelRequested_.store(true);
        workerThread_->quit();
        workerThread_->wait();
    }
}

void MainWindow::setupUi() {
    auto* st = style();

    // Toolbar (7-Zip style action bar)
    auto* toolbar = addToolBar("主工具栏");
    toolbar->setMovable(false);
    toolbar->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);

    actNew_ = toolbar->addAction(st->standardIcon(QStyle::SP_FileDialogNewFolder), "新建 ZIP", this, &MainWindow::onNewArchive);
    actOpen_ = toolbar->addAction(st->standardIcon(QStyle::SP_DialogOpenButton), "打开", this, &MainWindow::onOpenArchive);
    toolbar->addSeparator();
    actAddFiles_ = toolbar->addAction(st->standardIcon(QStyle::SP_FileIcon), "添加文件", this, &MainWindow::onAddFiles);
    actAddFolder_ = toolbar->addAction(st->standardIcon(QStyle::SP_DirIcon), "添加文件夹", this, &MainWindow::onAddFolder);
    actExtract_ = toolbar->addAction(st->standardIcon(QStyle::SP_DialogSaveButton), "解压", this, &MainWindow::onExtract);
    actDelete_ = toolbar->addAction(st->standardIcon(QStyle::SP_TrashIcon), "删除", this, &MainWindow::onDeleteSelected);
    toolbar->addSeparator();
    actTest_ = toolbar->addAction(st->standardIcon(QStyle::SP_DialogApplyButton), "测试校验", this, &MainWindow::onTestArchive);

    // Menu bar
    auto* fileMenu = menuBar()->addMenu("文件(&F)");
    fileMenu->addAction(actNew_);
    fileMenu->addAction(actOpen_);
    fileMenu->addSeparator();
    fileMenu->addAction("退出(&Q)", this, &QWidget::close);

    auto* archiveMenu = menuBar()->addMenu("压缩包(&A)");
    archiveMenu->addAction(actAddFiles_);
    archiveMenu->addAction(actAddFolder_);
    archiveMenu->addAction(actExtract_);
    archiveMenu->addAction(actDelete_);
    archiveMenu->addSeparator();
    archiveMenu->addAction(actTest_);

    // Central widget
    auto* central = new QWidget(this);
    auto* mainLayout = new QVBoxLayout(central);
    mainLayout->setContentsMargins(8, 8, 8, 4);
    mainLayout->setSpacing(6);

    // Path bar + search filter
    auto* navLayout = new QHBoxLayout();
    btnUp_ = new QPushButton("↑ 上一级", this);
    btnUp_->setEnabled(false);
    connect(btnUp_, &QPushButton::clicked, this, &MainWindow::onNavigateUp);

    pathEdit_ = new QLineEdit(this);
    pathEdit_->setReadOnly(true);
    pathEdit_->setPlaceholderText("请打开一个 .zip 文件，或直接将文件/压缩包拖入窗口...");

    filterEdit_ = new QLineEdit(this);
    filterEdit_->setPlaceholderText("筛选当前目录...");
    filterEdit_->setClearButtonEnabled(true);
    filterEdit_->setMaximumWidth(220);
    connect(filterEdit_, &QLineEdit::textChanged, this, &MainWindow::onFilterChanged);

    navLayout->addWidget(btnUp_);
    navLayout->addWidget(pathEdit_, 1);
    navLayout->addWidget(filterEdit_);
    mainLayout->addLayout(navLayout);

    // File list table
    table_ = new QTableWidget(this);
    table_->setColumnCount(6);
    table_->setHorizontalHeaderLabels({"名称", "原始大小", "压缩后", "压缩率", "修改时间", "属性"});
    table_->setSelectionBehavior(QAbstractItemView::SelectRows);
    table_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    table_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table_->setAlternatingRowColors(true);
    table_->setShowGrid(false);
    table_->verticalHeader()->setVisible(false);
    table_->verticalHeader()->setDefaultSectionSize(24);
    table_->setSortingEnabled(true);

    auto* header = table_->horizontalHeader();
    header->setSectionResizeMode(0, QHeaderView::Stretch);
    header->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(3, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(4, QHeaderView::ResizeToContents);
    header->setSectionResizeMode(5, QHeaderView::ResizeToContents);

    connect(table_, &QTableWidget::cellDoubleClicked, this, &MainWindow::onTableDoubleClicked);
    mainLayout->addWidget(table_, 1);

    setCentralWidget(central);

    // Status bar
    statusSummaryLabel_ = new QLabel("就绪", this);
    progressBar_ = new QProgressBar(this);
    progressBar_->setRange(0, 100);
    progressBar_->setMaximumWidth(220);
    progressBar_->setVisible(false);

    btnCancel_ = new QPushButton("取消", this);
    btnCancel_->setVisible(false);
    connect(btnCancel_, &QPushButton::clicked, this, &MainWindow::onCancelTask);

    statusBar()->addWidget(statusSummaryLabel_, 1);
    statusBar()->addPermanentWidget(progressBar_);
    statusBar()->addPermanentWidget(btnCancel_);

    setBusy(false);
}

void MainWindow::openArchive(const QString& filePath) {
    if (isBusy_) {
        return;
    }
    currentZipPath_ = qstringToPath(filePath);
    currentSubDir_.clear();
    filterEdit_->clear();
    refreshEntries();
}

void MainWindow::refreshEntries() {
    if (currentZipPath_.empty()) {
        allEntries_.clear();
        populateTable();
        updateWindowTitle();
        updateSummary();
        return;
    }

    try {
        allEntries_ = ZipArchive::listEntries(currentZipPath_);
        populateTable();
        updateWindowTitle();
        updateSummary();
    } catch (const std::exception& ex) {
        QMessageBox::critical(this, "打开失败", QString::fromUtf8(ex.what()));
        currentZipPath_.clear();
        allEntries_.clear();
        populateTable();
        updateWindowTitle();
        updateSummary();
    }
}

void MainWindow::populateTable() {
    table_->setSortingEnabled(false);
    table_->setRowCount(0);

    const bool hasArchive = !currentZipPath_.empty();
    actAddFiles_->setEnabled(hasArchive && !isBusy_);
    actAddFolder_->setEnabled(hasArchive && !isBusy_);
    actExtract_->setEnabled(hasArchive && !isBusy_);
    actDelete_->setEnabled(hasArchive && !isBusy_);
    actTest_->setEnabled(hasArchive && !isBusy_);
    btnUp_->setEnabled(hasArchive && !currentSubDir_.isEmpty() && !isBusy_);

    if (!hasArchive) {
        pathEdit_->clear();
        table_->setSortingEnabled(true);
        return;
    }

    const QString zipDisplay = pathToQString(currentZipPath_);
    pathEdit_->setText(currentSubDir_.isEmpty() ? zipDisplay : (zipDisplay + " / " + currentSubDir_));

    const QString filter = filterEdit_->text().trimmed();
    const QIcon dirIcon = style()->standardIcon(QStyle::SP_DirIcon);
    const QIcon fileIcon = style()->standardIcon(QStyle::SP_FileIcon);

    // Aggregate direct children of currentSubDir_
    struct FolderAgg {
        uint64_t uncompressed = 0;
        uint64_t compressed = 0;
        bool encrypted = false;
    };
    std::map<QString, FolderAgg> subFolders;
    std::vector<const ZipEntry*> directFiles;

    for (const auto& entry : allEntries_) {
        const QString fullName = QString::fromUtf8(entry.name.c_str());
        if (!fullName.startsWith(currentSubDir_)) {
            continue;
        }
        const QString rel = fullName.mid(currentSubDir_.size());
        if (rel.isEmpty()) {
            continue;
        }

        const qsizetype slashPos = rel.indexOf('/');
        if (slashPos >= 0) {
            const QString folderName = rel.left(slashPos);
            auto& agg = subFolders[folderName];
            agg.uncompressed += entry.uncompressedSize;
            agg.compressed += entry.compressedSize;
            agg.encrypted = agg.encrypted || entry.isEncrypted;
        } else if (!entry.isDirectory) {
            directFiles.push_back(&entry);
        }
    }

    auto appendRow = [&](bool isDir,
                         const QString& displayName,
                         const QString& fullPath,
                         qint64 entryIdx,
                         uint64_t rawSize,
                         uint64_t packedSize,
                         std::time_t mtime,
                         bool encrypted) {
        const int row = table_->rowCount();
        table_->insertRow(row);

        // Sort folders before files by prefixing sort key
        const QString sortPrefix = (displayName == "..") ? "0_" : (isDir ? "1_" : "2_");

        auto* nameItem = new SortableTableItem(isDir ? dirIcon : fileIcon, displayName);
        nameItem->setData(kRoleIsDir, isDir);
        nameItem->setData(kRoleFullPath, fullPath);
        nameItem->setData(kRoleEntryIndex, entryIdx);
        nameItem->setData(kRoleSortValue, sortPrefix + displayName);

        auto* sizeItem = new SortableTableItem(displayName == ".." ? "" : formatSize(rawSize));
        sizeItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        sizeItem->setData(kRoleSortValue, static_cast<double>(rawSize));

        auto* packedItem = new SortableTableItem(displayName == ".." ? "" : formatSize(packedSize));
        packedItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        packedItem->setData(kRoleSortValue, static_cast<double>(packedSize));

        double ratioVal = 0.0;
        QString ratioText;
        if (displayName != ".." && rawSize > 0) {
            ratioVal = (1.0 - static_cast<double>(packedSize) / static_cast<double>(rawSize)) * 100.0;
            ratioText = QString("%1%").arg(QString::number(ratioVal, 'f', 1));
        }
        auto* ratioItem = new SortableTableItem(ratioText);
        ratioItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
        ratioItem->setData(kRoleSortValue, ratioVal);

        QString timeText;
        if (mtime > 0) {
            timeText = QDateTime::fromSecsSinceEpoch(static_cast<qint64>(mtime)).toString("yyyy-MM-dd HH:mm");
        }
        auto* timeItem = new SortableTableItem(timeText);
        timeItem->setData(kRoleSortValue, static_cast<double>(mtime));

        QString attrText;
        if (isDir) {
            attrText = "目录";
        } else {
            attrText = encrypted ? "加密 (AES/ZIP)" : "普通";
        }
        auto* attrItem = new SortableTableItem(attrText);
        attrItem->setData(kRoleSortValue, attrText);

        table_->setItem(row, 0, nameItem);
        table_->setItem(row, 1, sizeItem);
        table_->setItem(row, 2, packedItem);
        table_->setItem(row, 3, ratioItem);
        table_->setItem(row, 4, timeItem);
        table_->setItem(row, 5, attrItem);
    };

    // Parent directory shortcut ".."
    if (!currentSubDir_.isEmpty()) {
        appendRow(true, "..", "..", -1, 0, 0, 0, false);
    }

    for (const auto& [folderName, agg] : subFolders) {
        if (!filter.isEmpty() && !folderName.contains(filter, Qt::CaseInsensitive)) {
            continue;
        }
        appendRow(true, folderName, currentSubDir_ + folderName + "/", -1,
                  agg.uncompressed, agg.compressed, 0, agg.encrypted);
    }

    for (const ZipEntry* entry : directFiles) {
        const QString fullName = QString::fromUtf8(entry->name.c_str());
        const QString fileName = fullName.mid(currentSubDir_.size());
        if (!filter.isEmpty() && !fileName.contains(filter, Qt::CaseInsensitive)) {
            continue;
        }
        appendRow(false, fileName, fullName, static_cast<qint64>(entry->index),
                  entry->uncompressedSize, entry->compressedSize, entry->mtime, entry->isEncrypted);
    }

    table_->setSortingEnabled(true);
    table_->sortByColumn(0, Qt::AscendingOrder);
}

void MainWindow::setBusy(bool busy, const QString& message) {
    isBusy_ = busy;
    const bool hasArchive = !currentZipPath_.empty();

    actNew_->setEnabled(!busy);
    actOpen_->setEnabled(!busy);
    actAddFiles_->setEnabled(!busy && hasArchive);
    actAddFolder_->setEnabled(!busy && hasArchive);
    actExtract_->setEnabled(!busy && hasArchive);
    actDelete_->setEnabled(!busy && hasArchive);
    actTest_->setEnabled(!busy && hasArchive);
    btnUp_->setEnabled(!busy && hasArchive && !currentSubDir_.isEmpty());

    progressBar_->setVisible(busy);
    btnCancel_->setVisible(busy);
    btnCancel_->setEnabled(busy);
    if (busy) {
        progressBar_->setValue(0);
        statusSummaryLabel_->setText(message);
    } else {
        updateSummary();
    }
}

void MainWindow::updateWindowTitle() {
    if (currentZipPath_.empty()) {
        setWindowTitle("KaedeZip - 轻量级 ZIP 压缩工具");
    } else {
        setWindowTitle(QString("%1 - KaedeZip").arg(pathToQString(currentZipPath_.filename())));
    }
}

void MainWindow::updateSummary() {
    if (currentZipPath_.empty()) {
        statusSummaryLabel_->setText("就绪 — 点击「新建 ZIP」或「打开」，或直接拖入文件/压缩包");
        return;
    }

    uint64_t fileCount = 0;
    uint64_t totalRaw = 0;
    uint64_t totalPacked = 0;
    for (const auto& e : allEntries_) {
        if (!e.isDirectory) {
            ++fileCount;
            totalRaw += e.uncompressedSize;
            totalPacked += e.compressedSize;
        }
    }

    double ratio = (totalRaw > 0)
                       ? (1.0 - static_cast<double>(totalPacked) / static_cast<double>(totalRaw)) * 100.0
                       : 0.0;
    statusSummaryLabel_->setText(
        QString("共 %1 个文件 | 原始: %2 | 压缩后: %3 | 节省: %4%")
            .arg(fileCount)
            .arg(formatSize(totalRaw), formatSize(totalPacked), QString::number(ratio, 'f', 1)));
}

std::vector<uint64_t> MainWindow::collectSelectedIndices() const {
    const auto selectedRows = table_->selectionModel()->selectedRows();
    if (selectedRows.isEmpty()) {
        return {};
    }

    std::set<uint64_t> indices;
    for (const QModelIndex& idx : selectedRows) {
        auto* item = table_->item(idx.row(), 0);
        if (!item) {
            continue;
        }
        const QString fullPath = item->data(kRoleFullPath).toString();
        if (fullPath == "..") {
            continue;
        }

        const bool isDir = item->data(kRoleIsDir).toBool();
        if (!isDir) {
            const qint64 entryIndex = item->data(kRoleEntryIndex).toLongLong();
            if (entryIndex >= 0) {
                indices.insert(static_cast<uint64_t>(entryIndex));
            }
        } else {
            for (const auto& e : allEntries_) {
                const QString name = QString::fromUtf8(e.name.c_str());
                if (name == fullPath || name.startsWith(fullPath)) {
                    indices.insert(e.index);
                }
            }
        }
    }

    return std::vector<uint64_t>(indices.begin(), indices.end());
}

bool MainWindow::hasEncryptedEntries(const std::vector<uint64_t>& indices) const {
    if (indices.empty()) {
        return std::any_of(allEntries_.begin(), allEntries_.end(),
                           [](const ZipEntry& e) { return e.isEncrypted; });
    }
    std::set<uint64_t> targetSet(indices.begin(), indices.end());
    for (const auto& e : allEntries_) {
        if (targetSet.count(e.index) && e.isEncrypted) {
            return true;
        }
    }
    return false;
}

bool MainWindow::promptPassword(const QString& title, const QString& label, std::string& outPassword) {
    bool ok = false;
    const QString pwd = QInputDialog::getText(this, title, label, QLineEdit::Password, {}, &ok);
    if (!ok) {
        return false;
    }
    outPassword = pwd.toStdString();
    return true;
}

bool MainWindow::promptCreateOptions(std::string& outPassword, int& outLevel) {
    QDialog dlg(this);
    dlg.setWindowTitle("压缩选项");
    dlg.setMinimumWidth(340);

    auto* form = new QFormLayout(&dlg);

    auto* levelCombo = new QComboBox(&dlg);
    levelCombo->addItem("0 - 仅存储 (不压缩，最快)", 0);
    levelCombo->addItem("1 - 极速压缩", 1);
    levelCombo->addItem("6 - 标准压缩 (推荐)", 6);
    levelCombo->addItem("9 - 极限压缩 (最慢)", 9);
    levelCombo->setCurrentIndex(2);

    auto* pwdEdit = new QLineEdit(&dlg);
    pwdEdit->setEchoMode(QLineEdit::Password);
    pwdEdit->setPlaceholderText("留空则不加密 (AES-256)");

    form->addRow("压缩等级:", levelCombo);
    form->addRow("加密密码:", pwdEdit);

    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dlg);
    connect(buttons, &QDialogButtonBox::accepted, &dlg, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dlg, &QDialog::reject);
    form->addRow(buttons);

    if (dlg.exec() != QDialog::Accepted) {
        return false;
    }

    outLevel = levelCombo->currentData().toInt();
    outPassword = pwdEdit->text().toStdString();
    return true;
}

void MainWindow::runAsyncTask(const QString& startMessage,
                              std::function<void(ProgressCallback)> task,
                              std::function<void()> onSuccess) {
    if (isBusy_) {
        return;
    }

    cancelRequested_.store(false);
    setBusy(true, startMessage);

    workerThread_ = QThread::create([this, task = std::move(task), onSuccess = std::move(onSuccess)]() {
        QString errorText;
        try {
            ProgressCallback cb = [this](double progress, const std::string& status) -> bool {
                if (cancelRequested_.load()) {
                    return false;
                }
                const int pct = std::clamp(static_cast<int>(progress * 100.0), 0, 100);
                const QString statusQ = QString::fromUtf8(status.c_str());
                QMetaObject::invokeMethod(
                    this,
                    [this, pct, statusQ]() {
                        progressBar_->setValue(pct);
                        statusSummaryLabel_->setText(statusQ);
                    },
                    Qt::QueuedConnection);
                return true;
            };
            task(cb);
        } catch (const std::exception& ex) {
            errorText = QString::fromUtf8(ex.what());
        }

        QMetaObject::invokeMethod(
            this,
            [this, errorText, onSuccess]() {
                if (workerThread_) {
                    workerThread_->wait();
                    workerThread_->deleteLater();
                    workerThread_ = nullptr;
                }
                setBusy(false);

                if (!errorText.isEmpty()) {
                    if (cancelRequested_.load()) {
                        statusSummaryLabel_->setText("操作已取消");
                    } else {
                        QMessageBox::warning(this, "操作失败", errorText);
                    }
                } else if (onSuccess) {
                    onSuccess();
                }
            },
            Qt::QueuedConnection);
    });

    workerThread_->start();
}

void MainWindow::onNewArchive() {
    const QStringList files = QFileDialog::getOpenFileNames(this, "选择要压缩的文件 (可多选)");
    std::vector<fs::path> inputs;
    if (!files.isEmpty()) {
        for (const QString& f : files) {
            inputs.push_back(qstringToPath(f));
        }
    } else {
        const QString dir = QFileDialog::getExistingDirectory(this, "或选择要压缩的文件夹");
        if (dir.isEmpty()) {
            return;
        }
        inputs.push_back(qstringToPath(dir));
    }

    const QString savePath = QFileDialog::getSaveFileName(this, "保存新建的 ZIP 压缩包", "archive.zip", "ZIP 压缩包 (*.zip)");
    if (savePath.isEmpty()) {
        return;
    }

    std::string password;
    int level = 6;
    if (!promptCreateOptions(password, level)) {
        return;
    }

    const fs::path targetZip = qstringToPath(savePath);
    runAsyncTask(
        "正在创建压缩包...",
        [targetZip, inputs, password, level](ProgressCallback cb) {
            ZipArchive::createArchive(targetZip, inputs, password, level, std::move(cb));
        },
        [this, savePath]() {
            openArchive(savePath);
            statusBar()->showMessage("压缩包创建成功", 3000);
        });
}

void MainWindow::onOpenArchive() {
    const QString path = QFileDialog::getOpenFileName(this, "打开 ZIP 压缩包", {}, "ZIP 压缩包 (*.zip);;所有文件 (*)");
    if (!path.isEmpty()) {
        openArchive(path);
    }
}

void MainWindow::onAddFiles() {
    if (currentZipPath_.empty()) {
        return;
    }
    const QStringList files = QFileDialog::getOpenFileNames(this, "选择要添加到压缩包的文件");
    if (files.isEmpty()) {
        return;
    }

    std::vector<fs::path> inputs;
    for (const QString& f : files) {
        inputs.push_back(qstringToPath(f));
    }

    std::string password;
    int level = 6;
    if (!promptCreateOptions(password, level)) {
        return;
    }

    const fs::path zipPath = currentZipPath_;
    const std::string subDir = currentSubDir_.toStdString();
    runAsyncTask(
        "正在添加文件...",
        [zipPath, inputs, subDir, password, level](ProgressCallback cb) {
            ZipArchive::addInputs(zipPath, inputs, subDir, password, level, std::move(cb));
        },
        [this]() {
            refreshEntries();
            statusBar()->showMessage("文件已添加到压缩包", 3000);
        });
}

void MainWindow::onAddFolder() {
    if (currentZipPath_.empty()) {
        return;
    }
    const QString dir = QFileDialog::getExistingDirectory(this, "选择要添加到压缩包的文件夹");
    if (dir.isEmpty()) {
        return;
    }

    std::string password;
    int level = 6;
    if (!promptCreateOptions(password, level)) {
        return;
    }

    const std::vector<fs::path> inputs = {qstringToPath(dir)};
    const fs::path zipPath = currentZipPath_;
    const std::string subDir = currentSubDir_.toStdString();
    runAsyncTask(
        "正在添加文件夹...",
        [zipPath, inputs, subDir, password, level](ProgressCallback cb) {
            ZipArchive::addInputs(zipPath, inputs, subDir, password, level, std::move(cb));
        },
        [this]() {
            refreshEntries();
            statusBar()->showMessage("文件夹已添加到压缩包", 3000);
        });
}

void MainWindow::onExtract() {
    if (currentZipPath_.empty()) {
        return;
    }

    const std::vector<uint64_t> selected = collectSelectedIndices();
    const QString title = selected.empty() ? "选择解压目标目录 (全部文件)" : "选择解压目标目录 (已选中项)";
    const QString outDir = QFileDialog::getExistingDirectory(this, title);
    if (outDir.isEmpty()) {
        return;
    }

    std::string password;
    if (hasEncryptedEntries(selected)) {
        if (!promptPassword("需要密码", "该压缩包包含加密文件，请输入密码:", password)) {
            return;
        }
    }

    const fs::path zipPath = currentZipPath_;
    const fs::path targetDir = qstringToPath(outDir);
    runAsyncTask(
        "正在解压...",
        [zipPath, targetDir, selected, password](ProgressCallback cb) {
            ZipArchive::extractEntries(zipPath, targetDir, selected, password, std::move(cb));
        },
        [this, outDir]() {
            QMessageBox::information(this, "解压完成", QString("文件已成功解压到:\n%1").arg(outDir));
        });
}

void MainWindow::onDeleteSelected() {
    if (currentZipPath_.empty()) {
        return;
    }
    const std::vector<uint64_t> selected = collectSelectedIndices();
    if (selected.empty()) {
        QMessageBox::information(this, "提示", "请先选中要删除的文件或文件夹。");
        return;
    }

    const auto reply = QMessageBox::question(
        this, "确认删除",
        QString("确定要从压缩包中永久删除选中的 %1 个条目吗？").arg(selected.size()),
        QMessageBox::Yes | QMessageBox::No);
    if (reply != QMessageBox::Yes) {
        return;
    }

    const fs::path zipPath = currentZipPath_;
    runAsyncTask(
        "正在删除条目...",
        [zipPath, selected](ProgressCallback cb) {
            ZipArchive::deleteEntries(zipPath, selected, std::move(cb));
        },
        [this]() {
            refreshEntries();
            statusBar()->showMessage("已删除选中条目", 3000);
        });
}

void MainWindow::onTestArchive() {
    if (currentZipPath_.empty()) {
        return;
    }

    std::string password;
    if (hasEncryptedEntries({})) {
        if (!promptPassword("需要密码", "校验加密压缩包需要输入密码:", password)) {
            return;
        }
    }

    const fs::path zipPath = currentZipPath_;
    runAsyncTask(
        "正在校验压缩包完整性...",
        [zipPath, password](ProgressCallback cb) {
            ZipArchive::testArchive(zipPath, password, std::move(cb));
        },
        [this]() {
            QMessageBox::information(this, "校验通过", "所有文件 CRC32 校验通过，压缩包完整无损！");
        });
}

void MainWindow::onNavigateUp() {
    if (currentSubDir_.isEmpty()) {
        return;
    }
    QString trimmed = currentSubDir_;
    if (trimmed.endsWith('/')) {
        trimmed.chop(1);
    }
    const qsizetype lastSlash = trimmed.lastIndexOf('/');
    currentSubDir_ = (lastSlash >= 0) ? trimmed.left(lastSlash + 1) : QString();
    populateTable();
}

void MainWindow::onTableDoubleClicked(int row, int /*column*/) {
    auto* item = table_->item(row, 0);
    if (!item || !item->data(kRoleIsDir).toBool()) {
        return;
    }
    const QString fullPath = item->data(kRoleFullPath).toString();
    if (fullPath == "..") {
        onNavigateUp();
    } else {
        currentSubDir_ = fullPath;
        populateTable();
    }
}

void MainWindow::onFilterChanged(const QString& /*text*/) {
    populateTable();
}

void MainWindow::onCancelTask() {
    cancelRequested_.store(true);
    btnCancel_->setEnabled(false);
    statusSummaryLabel_->setText("正在取消...");
}

void MainWindow::dragEnterEvent(QDragEnterEvent* event) {
    if (!isBusy_ && event->mimeData()->hasUrls()) {
        event->acceptProposedAction();
    }
}

void MainWindow::dropEvent(QDropEvent* event) {
    if (isBusy_) {
        return;
    }
    const auto urls = event->mimeData()->urls();
    std::vector<fs::path> droppedPaths;
    for (const QUrl& u : urls) {
        if (u.isLocalFile()) {
            droppedPaths.push_back(qstringToPath(u.toLocalFile()));
        }
    }
    if (droppedPaths.empty()) {
        return;
    }

    // If a single .zip file is dropped, open it directly.
    if (droppedPaths.size() == 1 &&
        QFileInfo(pathToQString(droppedPaths[0])).suffix().compare("zip", Qt::CaseInsensitive) == 0) {
        openArchive(pathToQString(droppedPaths[0]));
        return;
    }

    // If an archive is already open, add dropped items into current folder.
    if (!currentZipPath_.empty()) {
        const fs::path zipPath = currentZipPath_;
        const std::string subDir = currentSubDir_.toStdString();
        runAsyncTask(
            "正在添加拖入的文件...",
            [zipPath, droppedPaths, subDir](ProgressCallback cb) {
                ZipArchive::addInputs(zipPath, droppedPaths, subDir, {}, 6, std::move(cb));
            },
            [this]() {
                refreshEntries();
                statusBar()->showMessage("已添加拖入的文件", 3000);
            });
        return;
    }

    // Otherwise, prompt to create a new ZIP from dropped items.
    const QString savePath = QFileDialog::getSaveFileName(this, "保存为新的 ZIP 压缩包", "archive.zip", "ZIP 压缩包 (*.zip)");
    if (savePath.isEmpty()) {
        return;
    }
    const fs::path targetZip = qstringToPath(savePath);
    runAsyncTask(
        "正在创建压缩包...",
        [targetZip, droppedPaths](ProgressCallback cb) {
            ZipArchive::createArchive(targetZip, droppedPaths, {}, 6, std::move(cb));
        },
        [this, savePath]() {
            openArchive(savePath);
        });
}

void MainWindow::closeEvent(QCloseEvent* event) {
    if (isBusy_) {
        const auto reply = QMessageBox::question(
            this, "任务进行中",
            "当前有压缩/解压任务正在运行，确定要取消并退出吗？",
            QMessageBox::Yes | QMessageBox::No);
        if (reply != QMessageBox::Yes) {
            event->ignore();
            return;
        }
        cancelRequested_.store(true);
    }
    event->accept();
}

}  // namespace minizip
