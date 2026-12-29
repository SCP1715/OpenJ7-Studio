#include "mainwindow.h"

#include "calibrationplotwidget.h"
#include "calibrationresampler.h"

#include <QAbstractItemView>
#include <QColor>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QMessageBox>
#include <QLocale>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QTableWidget>
#include <QTabWidget>
#include <QVBoxLayout>

#include <algorithm>
#include <cmath>
#include <utility>

void MainWindow::resampleCalibrationByChain()
{
    if (!document_.isOpen() || !comparisonMode_ || activeCalibrationIndex_ < 0
        || activeCalibrationIndex_ >= visibleCalibrations_.size())
        return;

    const openj7::Calibration target = visibleCalibrations_.at(activeCalibrationIndex_);
    if (target.recordKind != openj7::CalibrationRecordKind::Numeric
        || (target.rows <= 1 && target.columns <= 1)) {
        QMessageBox::information(this, QStringLiteral("Нужна целевая карта"),
            QStringLiteral("Выберите редактируемую кривую или 2D-карту слева."));
        return;
    }

    QVector<int> sourceIndices;
    for (int index = 0; index < comparisonCalibrations_.size(); ++index) {
        const auto &calibration = comparisonCalibrations_.at(index);
        if (calibration.recordKind == openj7::CalibrationRecordKind::Numeric
            && calibration.valuesEditable
            && calibration.valueConversionKnown == target.valueConversionKnown
            && calibration.columns > 1 && calibration.elementWidth > 0
            && calibration.storage != openj7::StorageKind::UInt16Separated
            && sourceCalibrationMatchesBinary(calibration, comparisonDocument_,
                                                comparisonDualBankImage_))
            sourceIndices.append(index);
    }
    if (sourceIndices.isEmpty()) {
        QMessageBox::warning(this, QStringLiteral("Нет исходных карт"),
            QStringLiteral("Не найдены совместимые исходные карты с преобразованием "
                           "значений, согласованным с целевой калибровкой. Карты без "
                           "подтверждённого преобразования можно пересчитывать только "
                           "в raw-домене."));
        return;
    }

    QDialog chainDialog(this);
    chainDialog.setWindowTitle(QStringLiteral("Цепочка пересчёта калибровки"));
    chainDialog.setMinimumSize(760, 520);
    auto *chainLayout = new QVBoxLayout(&chainDialog);
    auto *description = new QLabel(
        QStringLiteral("Целевая карта: %1. Добавляйте шаги по порядку вычисления; "
                       "вход каждой оси можно связать с осью цели или результатом "
                       "любого предыдущего шага. За пределами оси используется "
                       "продолжение крайнего линейного отрезка.")
            .arg(target.name), &chainDialog);
    description->setWordWrap(true);
    chainLayout->addWidget(description);
    if (!target.valueConversionKnown) {
        auto *rawNotice = new QLabel(
            QStringLiteral("Для этой карты в .j7/A2L нет поддерживаемого "
                           "преобразования значений, поэтому расчёт выполняется в raw. "
                           "Оси с общей ссылкой или одинаковой подписью сопоставляются "
                           "по нормированной позиции, а разные размеры интерполируются. "
                           "Если результат предыдущего шага подаётся на ось следующей "
                           "карты, укажите raw-координаты этой оси через точку с запятой."),
            &chainDialog);
        rawNotice->setWordWrap(true);
        rawNotice->setStyleSheet(QStringLiteral("color: #805500;"));
        chainLayout->addWidget(rawNotice);
    }

    auto *stepList = new QListWidget(&chainDialog);
    chainLayout->addWidget(stepList, 1);
    auto *form = new QFormLayout;
    auto *sourceSearchEdit = new QLineEdit(&chainDialog);
    sourceSearchEdit->setPlaceholderText(QStringLiteral("Часть имени или раздела карты"));
    auto *sourceMapCombo = new QComboBox(&chainDialog);
    sourceMapCombo->setMinimumContentsLength(44);
    sourceMapCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    QVector<QPair<int, QString>> sourceOptions;
    for (const int index : sourceIndices) {
        const auto &calibration = comparisonCalibrations_.at(index);
        const QString shape = calibration.rows > 1
            ? QStringLiteral("2D") : QStringLiteral("1D");
        const QString location = calibration.path.join(QStringLiteral(" / "));
        sourceOptions.append(qMakePair(index,
            QStringLiteral("%1 — %2 (%3×%4, %5)")
                .arg(location, calibration.name)
                .arg(calibration.rows)
                .arg(calibration.columns)
                .arg(shape)));
    }
    for (const auto &option : sourceOptions)
        sourceMapCombo->addItem(option.second, option.first);
    auto *xInputCombo = new QComboBox(&chainDialog);
    auto *yInputCombo = new QComboBox(&chainDialog);
    auto *yInputLabel = new QLabel(QStringLiteral("Вход оси Y"), &chainDialog);
    auto *xAxisCoordinatesLabel = new QLabel(QStringLiteral("X-координаты"),
                                             &chainDialog);
    auto *yAxisCoordinatesLabel = new QLabel(QStringLiteral("Y-координаты"),
                                             &chainDialog);
    auto *xAxisCoordinatesEdit = new QLineEdit(&chainDialog);
    auto *yAxisCoordinatesEdit = new QLineEdit(&chainDialog);
    xAxisCoordinatesEdit->setPlaceholderText(
        QStringLiteral("введите точки через ;"));
    yAxisCoordinatesEdit->setPlaceholderText(
        QStringLiteral("введите точки через ;"));
    auto *outputNameEdit = new QLineEdit(&chainDialog);
    form->addRow(QStringLiteral("Найти карту"), sourceSearchEdit);
    form->addRow(QStringLiteral("Исходная карта"), sourceMapCombo);
    form->addRow(QStringLiteral("Вход оси X"), xInputCombo);
    form->addRow(yInputLabel, yInputCombo);
    form->addRow(xAxisCoordinatesLabel, xAxisCoordinatesEdit);
    form->addRow(yAxisCoordinatesLabel, yAxisCoordinatesEdit);
    form->addRow(QStringLiteral("Имя результата"), outputNameEdit);
    chainLayout->addLayout(form);

    QVector<openj7::CalibrationResampleStep> steps;
    auto inputLabel = [&](int binding) {
        if (binding == 0)
            return QStringLiteral("Целевая X: %1").arg(target.xAxisLabel);
        if (binding == 1)
            return QStringLiteral("Целевая Y: %1").arg(target.yAxisLabel);
        const int outputIndex = binding - 2;
        if (outputIndex >= 0 && outputIndex < steps.size())
            return QStringLiteral("Шаг %1: %2")
                .arg(outputIndex + 1).arg(steps.at(outputIndex).outputName);
        return QStringLiteral("Не задано");
    };
    auto parseCoordinates = [](const QString &text, int expectedCount,
                               QVector<double> *coordinates, QString *error) {
        if (!coordinates)
            return false;
        coordinates->clear();
        if (text.trimmed().isEmpty())
            return true;
        const QStringList tokens = text.split(QLatin1Char(';'), Qt::SkipEmptyParts);
        if (tokens.size() != expectedCount) {
            if (error)
                *error = QStringLiteral("Ожидается %1 координат, получено %2.")
                    .arg(expectedCount).arg(tokens.size());
            return false;
        }
        const QLocale systemLocale = QLocale::system();
        for (const QString &token : tokens) {
            bool ok = false;
            double value = systemLocale.toDouble(token.trimmed(), &ok);
            if (!ok)
                value = QLocale::c().toDouble(token.trimmed(), &ok);
            if (!ok || !std::isfinite(value)) {
                if (error)
                    *error = QStringLiteral("Не удалось прочитать координату «%1».")
                        .arg(token.trimmed());
                return false;
            }
            coordinates->append(value);
        }
        return true;
    };
    auto appendBinding = [](QComboBox *combo, int binding, const QString &label) {
        combo->addItem(label, binding);
    };
    auto bestBinding = [&](const openj7::Calibration &source, bool xAxis,
                           QComboBox *combo) {
        if (combo->count() <= 0)
            return;
        const QString sourceUnit = xAxis ? source.xAxisUnit : source.yAxisUnit;
        const QString sourceLabel = xAxis ? source.xAxisLabel : source.yAxisLabel;
        const QString sourceReference = xAxis
            ? source.xAxisReference : source.yAxisReference;
        int bestIndex = 0;
        int bestScore = -1;
        for (int index = 0; index < combo->count(); ++index) {
            const int binding = combo->itemData(index).toInt();
            int score = 0;
            if (binding == 0 || binding == 1) {
                const bool targetX = binding == 0;
                const QString unit = targetX ? target.xAxisUnit : target.yAxisUnit;
                const QString label = targetX ? target.xAxisLabel : target.yAxisLabel;
                const QString reference = targetX
                    ? target.xAxisReference : target.yAxisReference;
                if (!sourceReference.isEmpty() && sourceReference == reference)
                    score = 5;
                else if (!sourceUnit.isEmpty() && sourceUnit == unit)
                    score = 4;
                else if (!sourceLabel.isEmpty() && sourceLabel == label)
                    score = 3;
            } else {
                const int outputIndex = binding - 2;
                if (outputIndex >= 0 && outputIndex < steps.size()) {
                    const auto &previous = comparisonCalibrations_.at(
                        steps.at(outputIndex).sourceCalibrationIndex);
                    if (!sourceUnit.isEmpty() && sourceUnit == previous.valueUnit)
                        score = 4;
                    else if (!sourceLabel.isEmpty()
                             && sourceLabel == previous.valueAxisLabel)
                        score = 3;
                }
            }
            if (score > bestScore) {
                bestIndex = index;
                bestScore = score;
            }
        }
        combo->setCurrentIndex(bestIndex);
    };
    auto rebuildBindings = [&] {
        xInputCombo->clear();
        yInputCombo->clear();
        appendBinding(xInputCombo, 0,
                      QStringLiteral("Целевая X: %1 [%2]")
                          .arg(target.xAxisLabel, target.xAxisUnit));
        if (target.rows > 1)
            appendBinding(xInputCombo, 1,
                          QStringLiteral("Целевая Y: %1 [%2]")
                              .arg(target.yAxisLabel, target.yAxisUnit));
        appendBinding(yInputCombo, 0,
                      QStringLiteral("Целевая X: %1 [%2]")
                          .arg(target.xAxisLabel, target.xAxisUnit));
        if (target.rows > 1)
            appendBinding(yInputCombo, 1,
                          QStringLiteral("Целевая Y: %1 [%2]")
                              .arg(target.yAxisLabel, target.yAxisUnit));
        for (int index = 0; index < steps.size(); ++index) {
            const auto &previous = comparisonCalibrations_.at(
                steps.at(index).sourceCalibrationIndex);
            appendBinding(xInputCombo, 2 + index,
                          QStringLiteral("Шаг %1: %2 [%3]")
                              .arg(index + 1).arg(steps.at(index).outputName,
                                                 previous.valueUnit));
            appendBinding(yInputCombo, 2 + index,
                          QStringLiteral("Шаг %1: %2 [%3]")
                              .arg(index + 1).arg(steps.at(index).outputName,
                                                 previous.valueUnit));
        }
        if (sourceMapCombo->currentIndex() < 0) {
            yInputLabel->setVisible(false);
            yInputCombo->setVisible(false);
            xAxisCoordinatesLabel->setVisible(false);
            xAxisCoordinatesEdit->setVisible(false);
            yAxisCoordinatesLabel->setVisible(false);
            yAxisCoordinatesEdit->setVisible(false);
            outputNameEdit->clear();
            return;
        }
        const auto &selectedSource = comparisonCalibrations_.at(
            sourceMapCombo->currentData().toInt());
        const bool hasYInput = selectedSource.rows > 1;
        const QString coordinateDomain = target.valueConversionKnown
            ? QStringLiteral("физ.") : QStringLiteral("raw");
        yInputLabel->setVisible(hasYInput);
        yInputCombo->setVisible(hasYInput);
        const bool hasXCoordinates = selectedSource.xAxisValues.size()
            == selectedSource.columns;
        const bool hasYCoordinates = selectedSource.yAxisValues.size()
            == selectedSource.rows;
        xAxisCoordinatesLabel->setVisible(!hasXCoordinates);
        xAxisCoordinatesEdit->setVisible(!hasXCoordinates);
        yAxisCoordinatesLabel->setVisible(hasYInput && !hasYCoordinates);
        yAxisCoordinatesEdit->setVisible(hasYInput && !hasYCoordinates);
        xAxisCoordinatesLabel->setText(
            QStringLiteral("X-координаты (%1, %2)")
                .arg(selectedSource.columns).arg(coordinateDomain));
        yAxisCoordinatesLabel->setText(
            QStringLiteral("Y-координаты (%1, %2)")
                .arg(selectedSource.rows).arg(coordinateDomain));
        xAxisCoordinatesEdit->setPlaceholderText(
            QStringLiteral("%1 чисел через ;, например 0; 20; 40")
                .arg(selectedSource.columns));
        yAxisCoordinatesEdit->setPlaceholderText(
            QStringLiteral("%1 чисел через ;").arg(selectedSource.rows));
        bestBinding(selectedSource, true, xInputCombo);
        if (hasYInput)
            bestBinding(selectedSource, false, yInputCombo);
        QString defaultName = selectedSource.valueAxisLabel;
        if (defaultName.isEmpty())
            defaultName = selectedSource.name;
        outputNameEdit->setText(defaultName);
    };
    auto filterSourceMaps = [&] {
        const int previousSourceIndex = sourceMapCombo->currentData().toInt();
        const QString filter = sourceSearchEdit->text().simplified();
        const QSignalBlocker blocker(sourceMapCombo);
        sourceMapCombo->clear();
        int restoredIndex = -1;
        for (const auto &option : sourceOptions) {
            if (!filter.isEmpty()
                && !option.second.contains(filter, Qt::CaseInsensitive))
                continue;
            sourceMapCombo->addItem(option.second, option.first);
            if (option.first == previousSourceIndex)
                restoredIndex = sourceMapCombo->count() - 1;
        }
        if (restoredIndex < 0 && sourceMapCombo->count() > 0)
            restoredIndex = 0;
        sourceMapCombo->setCurrentIndex(restoredIndex);
    };
    connect(sourceMapCombo, qOverload<int>(&QComboBox::currentIndexChanged),
            &chainDialog, [&] {
        xAxisCoordinatesEdit->clear();
        yAxisCoordinatesEdit->clear();
        rebuildBindings();
    });
    connect(sourceSearchEdit, &QLineEdit::textChanged, &chainDialog, [&] {
        xAxisCoordinatesEdit->clear();
        yAxisCoordinatesEdit->clear();
        filterSourceMaps();
        rebuildBindings();
    });
    rebuildBindings();

    auto *addStepButton = new QPushButton(QStringLiteral("Добавить шаг"), &chainDialog);
    auto *removeStepButton = new QPushButton(QStringLiteral("Удалить выбранный шаг"),
                                             &chainDialog);
    auto *stepButtons = new QHBoxLayout;
    stepButtons->addWidget(addStepButton);
    stepButtons->addWidget(removeStepButton);
    stepButtons->addStretch(1);
    chainLayout->addLayout(stepButtons);
    connect(addStepButton, &QPushButton::clicked, &chainDialog, [&] {
        if (sourceMapCombo->currentIndex() < 0) {
            QMessageBox::information(&chainDialog, QStringLiteral("Нет подходящей карты"),
                QStringLiteral("Измените строку поиска, чтобы выбрать исходную карту."));
            return;
        }
        const int sourceIndex = sourceMapCombo->currentData().toInt();
        if (sourceIndex < 0 || sourceIndex >= comparisonCalibrations_.size())
            return;
        const auto &source = comparisonCalibrations_.at(sourceIndex);
        const QString outputName = outputNameEdit->text().trimmed();
        if (outputName.isEmpty()) {
            QMessageBox::warning(&chainDialog, QStringLiteral("Нужно имя результата"),
                                 QStringLiteral("Укажите имя результата шага."));
            return;
        }
        for (const auto &step : steps) {
            if (step.outputName.compare(outputName, Qt::CaseInsensitive) == 0) {
                QMessageBox::warning(&chainDialog, QStringLiteral("Повтор имени результата"),
                    QStringLiteral("В цепочке уже есть результат с таким именем."));
                return;
            }
        }
        openj7::CalibrationResampleStep step;
        step.sourceCalibrationIndex = sourceIndex;
        step.xInput = xInputCombo->currentData().toInt();
        step.yInput = source.rows > 1 ? yInputCombo->currentData().toInt() : -1;
        step.outputName = outputName;
        QString coordinateError;
        if (!parseCoordinates(xAxisCoordinatesEdit->text(), source.columns,
                              &step.xAxisCoordinates, &coordinateError)) {
            QMessageBox::warning(&chainDialog, QStringLiteral("Неверные X-координаты"),
                                 coordinateError);
            return;
        }
        if (source.rows > 1
            && !parseCoordinates(yAxisCoordinatesEdit->text(), source.rows,
                                 &step.yAxisCoordinates, &coordinateError)) {
            QMessageBox::warning(&chainDialog, QStringLiteral("Неверные Y-координаты"),
                                 coordinateError);
            return;
        }
        steps.append(step);
        QString summary = QStringLiteral("%1: %2; X ← %3")
            .arg(steps.size()).arg(source.name, inputLabel(step.xInput));
        if (source.rows > 1)
            summary += QStringLiteral("; Y ← %1").arg(inputLabel(step.yInput));
        summary += QStringLiteral("; результат «%1»").arg(step.outputName);
        stepList->addItem(summary);
        xAxisCoordinatesEdit->clear();
        yAxisCoordinatesEdit->clear();
        rebuildBindings();
    });
    connect(removeStepButton, &QPushButton::clicked, &chainDialog, [&] {
        const int selectedRow = stepList->currentRow();
        if (selectedRow < 0 || selectedRow >= steps.size())
            return;
        if (selectedRow != steps.size() - 1) {
            QMessageBox::information(&chainDialog, QStringLiteral("Сначала удалите поздние шаги"),
                QStringLiteral("Шаг можно удалить, когда он последний в цепочке: "
                               "следующие шаги могут использовать его результат."));
            return;
        }
        steps.removeLast();
        delete stepList->takeItem(stepList->count() - 1);
        rebuildBindings();
    });

    auto *chainButtons = new QDialogButtonBox(QDialogButtonBox::Cancel, &chainDialog);
    auto *previewButton = chainButtons->addButton(QStringLiteral("Предпросмотр"),
                                                  QDialogButtonBox::AcceptRole);
    chainLayout->addWidget(chainButtons);
    connect(previewButton, &QPushButton::clicked, &chainDialog, [&] {
        if (steps.isEmpty()) {
            QMessageBox::information(&chainDialog, QStringLiteral("Пустая цепочка"),
                                     QStringLiteral("Добавьте хотя бы один шаг пересчёта."));
            return;
        }
        chainDialog.accept();
    });
    connect(chainButtons, &QDialogButtonBox::rejected, &chainDialog, &QDialog::reject);
    if (chainDialog.exec() != QDialog::Accepted)
        return;

    QVector<int> cells = selectedPointIndices_;
    const int targetCellCount = target.rows * target.columns;
    cells.erase(std::remove_if(cells.begin(), cells.end(), [targetCellCount](int index) {
        return index < 0 || index >= targetCellCount;
    }), cells.end());
    const auto result = openj7::CalibrationResampler::calculate(
        target, static_cast<quint64>(binaryBase_->value()), cells,
        comparisonCalibrations_, comparisonDocument_, steps);
    if (!result.ok()) {
        QMessageBox::warning(this, QStringLiteral("Не удалось пересчитать карту"), result.error);
        return;
    }

    QVector<qint64> originalRawValues;
    QVector<double> previewValues;
    originalRawValues.reserve(targetCellCount);
    previewValues.reserve(targetCellCount);
    for (int index = 0; index < targetCellCount; ++index) {
        qint64 rawValue = 0;
        QString readError;
        if (!document_.readCell(cellOffset(target, index), target.elementWidth,
                                target.storage, &rawValue, nullptr, &readError)) {
            QMessageBox::warning(this, QStringLiteral("Не удалось прочитать целевую карту"),
                                 readError);
            return;
        }
        originalRawValues.append(rawValue);
        double displayedValue = static_cast<double>(rawValue);
        if (!result.rawDomain && !target.rawToPhysical(rawValue, &displayedValue)) {
            QMessageBox::warning(this, QStringLiteral("Не удалось отобразить результат"),
                QStringLiteral("Не удалось перевести исходную ячейку %1 в физические "
                               "единицы для предпросмотра.").arg(index + 1));
            return;
        }
        previewValues.append(displayedValue);
    }
    for (const auto &cell : result.cells) {
        if (cell.index >= 0 && cell.index < previewValues.size())
            previewValues[cell.index] = result.rawDomain
                ? static_cast<double>(cell.rawValue) : cell.outputValue;
    }

    QDialog previewDialog(this);
    previewDialog.setWindowTitle(QStringLiteral("Предпросмотр пересчёта"));
    previewDialog.resize(960, 640);
    previewDialog.setMinimumSize(780, 520);
    auto *previewLayout = new QVBoxLayout(&previewDialog);
    const int extrapolatedCount = static_cast<int>(std::count_if(
        result.cells.cbegin(), result.cells.cend(),
        [](const openj7::ResampledCell &cell) { return cell.extrapolated; }));
    auto *previewInfo = new QLabel(
        QStringLiteral("Будет изменено ячеек: %1. Линейная экстраполяция применена "
                       "к ячейкам: %2. Результат можно отменить через Ctrl+Z.")
            .arg(result.cells.size()).arg(extrapolatedCount), &previewDialog);
    previewInfo->setWordWrap(true);
    previewLayout->addWidget(previewInfo);

    auto *previewTabs = new QTabWidget(&previewDialog);
    auto *previewPlot = new CalibrationPlotWidget(previewTabs);
    const bool isSurface = target.rows > 1 && target.columns > 1;
    previewPlot->setData(target.rows, target.columns, previewValues, false,
                         0.0, 0.0, {}, target.xAxisLabel, target.yAxisLabel,
                         target.valueAxisLabel, target.xAxisValues, target.yAxisValues);
    previewPlot->setThreeDimensional(isSurface);
    previewPlot->setSliceIndex(0);
    if (result.cells.size() < targetCellCount) {
        QVector<int> changedIndices;
        changedIndices.reserve(result.cells.size());
        for (const auto &cell : result.cells)
            changedIndices.append(cell.index);
        previewPlot->setSelectedIndices(std::move(changedIndices));
    }
    previewTabs->addTab(previewPlot, isSurface ? QStringLiteral("Поверхность")
                                                : QStringLiteral("График"));

    auto *mapTable = new QTableWidget(target.rows, target.columns, previewTabs);
    mapTable->verticalHeader()->setVisible(true);
    mapTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    mapTable->setAlternatingRowColors(true);
    auto formatAxis = [](const QVector<double> &coordinates, int index, int count) {
        return coordinates.size() == count
            ? QString::number(coordinates.at(index), 'g', 6)
            : QString::number(index);
    };
    for (int column = 0; column < target.columns; ++column) {
        auto *header = new QTableWidgetItem(formatAxis(
            target.xAxisValues, column, target.columns));
        if (!target.xAxisLabel.isEmpty())
            header->setToolTip(target.xAxisLabel);
        mapTable->setHorizontalHeaderItem(column, header);
    }
    for (int row = 0; row < target.rows; ++row) {
        auto *header = new QTableWidgetItem(formatAxis(
            target.yAxisValues, row, target.rows));
        if (!target.yAxisLabel.isEmpty())
            header->setToolTip(target.yAxisLabel);
        mapTable->setVerticalHeaderItem(row, header);
    }
    const auto valueBounds = std::minmax_element(previewValues.cbegin(),
                                                 previewValues.cend());
    const double valueSpan = qMax(1e-12, *valueBounds.second - *valueBounds.first);
    for (int row = 0; row < target.rows; ++row) {
        for (int column = 0; column < target.columns; ++column) {
            const double value = previewValues.at(row * target.columns + column);
            auto *item = new QTableWidgetItem(QString::number(value, 'g', 8));
            item->setTextAlignment(Qt::AlignCenter);
            const double fraction = qBound(0.0,
                (value - *valueBounds.first) / valueSpan, 1.0);
            item->setBackground(QColor::fromHsv(
                qBound(0, 245 - qRound(fraction * 245.0), 245), 145, 245));
            mapTable->setItem(row, column, item);
        }
    }
    mapTable->resizeColumnsToContents();
    previewTabs->addTab(mapTable, QStringLiteral("Таблица"));

    auto *changeTable = new QTableWidget(result.cells.size(), 5, previewTabs);
    changeTable->setHorizontalHeaderLabels({QStringLiteral("Ячейка"),
        QStringLiteral("До, raw"), QStringLiteral("После, raw"),
        result.rawDomain ? QStringLiteral("Результат, raw")
                         : QStringLiteral("Результат, физ."),
        QStringLiteral("Режим")});
    changeTable->verticalHeader()->hide();
    changeTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
    for (int row = 0; row < result.cells.size(); ++row) {
        const auto &cell = result.cells.at(row);
        const QStringList columns{QString::number(cell.index + 1),
            QString::number(originalRawValues.at(cell.index)),
            QString::number(cell.rawValue), QString::number(cell.outputValue, 'g', 10),
            cell.extrapolated ? QStringLiteral("Экстраполяция")
                              : QStringLiteral("Интерполяция")};
        for (int column = 0; column < columns.size(); ++column) {
            auto *item = new QTableWidgetItem(columns.at(column));
            if (cell.extrapolated)
                item->setBackground(QColor(255, 242, 204));
            changeTable->setItem(row, column, item);
        }
    }
    changeTable->resizeColumnsToContents();
    previewTabs->addTab(changeTable, QStringLiteral("Изменения"));
    previewLayout->addWidget(previewTabs, 1);

    auto *previewButtons = new QDialogButtonBox(QDialogButtonBox::Cancel, &previewDialog);
    auto *applyButton = previewButtons->addButton(QStringLiteral("Применить к BIN"),
                                                  QDialogButtonBox::AcceptRole);
    previewLayout->addWidget(previewButtons);
    connect(applyButton, &QPushButton::clicked, &previewDialog, &QDialog::accept);
    connect(previewButtons, &QDialogButtonBox::rejected, &previewDialog, &QDialog::reject);
    if (previewDialog.exec() != QDialog::Accepted)
        return;

    QVector<QPair<int, qint64>> changes;
    changes.reserve(result.cells.size());
    for (const auto &cell : result.cells)
        changes.append(qMakePair(cell.index, cell.rawValue));
    writeCalibrationRawValues(changes);
}
