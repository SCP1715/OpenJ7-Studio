#pragma once

#include <QPointF>
#include <QString>
#include <QWidget>
#include <QVector>

#include <functional>

class QWheelEvent;
class QRubberBand;

class CalibrationPlotWidget final : public QWidget {
public:
    explicit CalibrationPlotWidget(QWidget *parent = nullptr);

    void setData(int rows, int columns, QVector<double> values, bool editable,
                 double displayMinimum, double displayMaximum,
                 std::function<void(int, double)> valueChanged,
                 QString xAxisLabel = {}, QString yAxisLabel = {},
                 QString valueAxisLabel = {},
                 QVector<double> xAxisValues = {},
                 QVector<double> yAxisValues = {});
    void setSelectionChanged(std::function<void(QVector<int>)> selectionChanged);
    void setPointDoubleClicked(std::function<void(int, double)> pointDoubleClicked);
    void setSelectedIndices(QVector<int> indices);
    void setThreeDimensional(bool enabled);
    void setSliceIndex(int row);

    QSize minimumSizeHint() const override;

protected:
    void paintEvent(QPaintEvent *event) override;
    void mousePressEvent(QMouseEvent *event) override;
    void mouseMoveEvent(QMouseEvent *event) override;
    void mouseReleaseEvent(QMouseEvent *event) override;
    void mouseDoubleClickEvent(QMouseEvent *event) override;
    void wheelEvent(QWheelEvent *event) override;

private:
    int pointIndexAt(const QPoint &position) const;
    void selectPoint(int index, bool additive);
    void selectIndices(QVector<int> indices, bool additive);
    void editPointAt(const QPoint &position);
    QPointF vectorPoint(int index, double value) const;
    qreal axisFraction(int index, int count,
                       const QVector<double> &coordinates) const;
    QString axisTickLabel(int index, int count,
                          const QVector<double> &coordinates) const;

    int rows_ = 1;
    int columns_ = 1;
    QVector<double> values_;
    QVector<QPointF> pointPositions_;
    QVector<int> selectedIndices_;
    QRubberBand *selectionRubberBand_ = nullptr;
    bool editable_ = false;
    double displayMinimum_ = 0.0;
    double displayMaximum_ = 1.0;
    QString xAxisLabel_;
    QString yAxisLabel_;
    QString valueAxisLabel_;
    QVector<double> xAxisValues_;
    QVector<double> yAxisValues_;
    QPoint lastMousePosition_;
    QPoint pressPosition_;
    qreal azimuthDegrees_ = -35.0;
    qreal elevationDegrees_ = 25.0;
    qreal zoomFactor_ = 1.0;
    int sliceIndex_ = 0;
    int pressedPointIndex_ = -1;
    bool threeDimensional_ = true;
    bool rotating_ = false;
    bool draggingPoint_ = false;
    bool selectingRectangle_ = false;
    bool rectangleSelectionAdditive_ = false;
    std::function<void(int, double)> valueChanged_;
    std::function<void(QVector<int>)> selectionChanged_;
    std::function<void(int, double)> pointDoubleClicked_;
};
