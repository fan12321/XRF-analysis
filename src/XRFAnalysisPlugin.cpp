#include "XRFAnalysisPlugin.h"

#include "ChartWidget.h"
#include "GMM.h"

#include <DatasetsMimeData.h>
#include <AbstractProjectManager.h>

#include <vector>
#include <random>
#include <limits>
#include <algorithm>

#include <QString>
#include <QStringList>
#include <QVariant>
#include <QVariantList>
#include <QVariantMap>
#include <QSet>
#include <QMimeData>
#include <QDebug>
#include <QtConcurrent>
#include <QFuture>

#include <omp.h>

Q_PLUGIN_METADATA(IID "studio.manivault.XRFAnalysisPlugin")

using namespace mv;

const int HISTOGRAM_RESOLUTION = 32;

std::vector<int> histogramCalculation(std::vector<float> &arr, float min, float max, int resolution = HISTOGRAM_RESOLUTION, int bucketSize = -1)
{
    std::vector<int> histogram(resolution);
    if (min == max)
        return histogram;
    for (float val : arr)
    {
        int bucketId = static_cast<int>((resolution - 1) * (val - min) / (max - min));
        if (bucketSize > 0) {
            while (histogram[bucketId] == bucketSize) {
                bucketId += 1;
            }
        }
        histogram[bucketId] += 1;
    }

    return histogram;
};

int numberOfPeaksCalculation(std::vector<int> &histogram)
{
    int resolution = histogram.size();
    if (resolution == 0) return 0;

    int peakValue = histogram[0];
    for (auto val: histogram) {
        peakValue = (peakValue > val)? val: peakValue;
    }

    int cnt = 0;
    if (histogram[0] > histogram[1])
        cnt += 1;
    for (int i = 1; i < resolution - 1; i++)
    {
        if (
            histogram[i] >= histogram[i - 1] &&
            histogram[i] > histogram[i + 1] &&
            histogram[i] > peakValue * 0.05)
        {
            cnt += 1;
        }
    }
    if (histogram[resolution-1] > histogram[resolution-2])
        cnt += 1;

    return cnt;
};

float meanCalculation(std::vector<float>& arr) {
    if (arr.empty())
        return 0.0f;

    auto count = static_cast<float>(arr.size());
    return std::reduce(arr.begin(), arr.end()) / count;
};

float varCalculation(std::vector<float>& arr) {
    if (arr.empty())
        return 0.0f;

    int size = arr.size();
    float mean = std::reduce(arr.begin(), arr.end()) / static_cast<float>(size);
    
    std::vector<float> diff(size);
    #pragma omp parallel for
    for (int i=0; i<size; i++) {
        diff[i] = (arr[i] - mean) * (arr[i] - mean);
    }
    return (size>1)? std::reduce(diff.begin(), diff.end()) / (size-1) : 0.0;
};

float sdCalculation(std::vector<float>& arr) {
    return std::sqrt(varCalculation(arr));
};


XRFAnalysisPlugin::XRFAnalysisPlugin(const PluginFactory *factory) : ViewPlugin(factory),
                                                                     _subsetModel(new SubsetModel(this)),
                                                                     _selectionModel(_subsetModel),
                                                                     _currentSubset(nullptr), 
                                                                     _chartWidget(nullptr),
                                                                     _dropWidget(nullptr),
                                                                     _currentDataSet(nullptr),
                                                                     _clusterDataset(nullptr), 
                                                                     _statisticsAction(this, "Statistics"),
                                                                     _addSubsetAction(this, "Set ROI"),
                                                                     _linkChannelViewAction(this, "Link channel view"), 
                                                                     _primaryToolbarAction(this, "Primary toolbar"),
                                                                     _functionWidgetAction(this, "Functions")
{
    getLearningCenterAction().addVideos(QStringList({"Practitioner", "Developer"}));

    _primaryToolbarAction.setDefaultWidgetFlags(GroupAction::Horizontal);
    _primaryToolbarAction.addAction(&_statisticsAction);
    _primaryToolbarAction.addAction(&_addSubsetAction);
    // _primaryToolbarAction.addAction(&_linkChannelViewAction);
    _linkChannelViewAction.setIconByName("window-maximize");
    _linkChannelViewAction.setText("Link channel view");
}

void XRFAnalysisPlugin::init()
{
    lastUpdate = std::chrono::system_clock::now();
    getWidget().setSizePolicy(QSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding));

    // Create layout
    auto layout = new QVBoxLayout();
    layout->setContentsMargins(0, 0, 0, 0);

    layout->setSpacing(0);
    layout->addWidget(_primaryToolbarAction.createWidget(&getWidget()));

    // Create chart widget and set html contents of webpage
    _chartWidget = new ChartWidget(this);
    _chartWidget->setPage(":xrf_chart/xrf.html", "qrc:/xrf_chart/");

    // Add widget to layout
    layout->addWidget(_chartWidget, 100);

    // Apply the layout
    getWidget().setLayout(layout);

    addDockingAction(&_functionWidgetAction, nullptr, DockAreaFlag::Left, true, AutoHideLocation::Right, QSize(300, 300));

    // Instantiate new drop widget: See ExampleViewPlugin for details
    _dropWidget = new DropWidget(_chartWidget);
    _dropWidget->setDropIndicatorWidget(new DropWidget::DropIndicatorWidget(&getWidget(), "No data loaded", "Drag the XRFAnalysisPlugin in this view"));

    _dropWidget->initialize([this](const QMimeData *mimeData) -> DropWidget::DropRegions
                            {

        // A drop widget can contain zero or more drop regions
        DropWidget::DropRegions dropRegions;

        const auto datasetsMimeData = dynamic_cast<const DatasetsMimeData*>(mimeData);


        if (datasetsMimeData == nullptr)
            return dropRegions;

        if (datasetsMimeData->getDatasets().count() > 1)
            return dropRegions;

        const auto dataset = datasetsMimeData->getDatasets().first();
        const auto datasetGuiName = dataset->text();
        const auto datasetId = dataset->getId();
        const auto dataType = dataset->getDataType();
        const auto dataTypes = DataTypes({ PointType, ClusterType });

        if (dataTypes.contains(dataType)) {

            if (datasetId == getCurrentDataSetID()) {
                dropRegions << new DropWidget::DropRegion(this, "Warning", "Data already loaded", "exclamation-circle", false);
            }
            else if (dataType == ClusterType) {
                auto candidateDataset = mv::data().getDataset<Clusters>(datasetId);

                dropRegions << new DropWidget::DropRegion(this, "Cluster", QString("Apply cluster set %1").arg(datasetGuiName), "map-marker-alt", true, [this, candidateDataset]() {
                    applyClusterSet(candidateDataset);
                    _dropWidget->setShowDropIndicator(false);
                    });
            }
            else if (dataType == PointType) {
                auto candidateDataset = mv::data().getDataset<Points>(datasetId);

                dropRegions << new DropWidget::DropRegion(this, "Points", QString("Visualize %1 as parallel coordinates").arg(datasetGuiName), "map-marker-alt", true, [this, candidateDataset]() {
                    loadData({ candidateDataset });
                    _dropWidget->setShowDropIndicator(false);
                    });

            }
        }
        else {
            dropRegions << new DropWidget::DropRegion(this, "Incompatible data", "This type of data is not supported", "exclamation-circle", false);
        }

        return dropRegions; });

    const auto scanChannelViews = [this]() -> void
    {
        auto viewFactory = mv::plugins().getPluginFactory("Channel View JS");
        QStringList names;
        QString currentScatterplot = _linkChannelViewAction.getCurrentText();
        names << "Empty";
        if (viewFactory)
        {
            for (auto plugin : mv::plugins().getPluginsByFactory(viewFactory))
            {
                names << plugin->getGuiName();
            }
        }
        if (currentScatterplot == "") currentScatterplot = "Empty";
        _linkChannelViewAction.initialize(names, currentScatterplot);
    };

    connect(&mv::plugins(), &AbstractPluginManager::pluginAdded, this, scanChannelViews);
    connect(&_linkChannelViewAction, &OptionAction::currentIndexChanged, this, [this]() {
        auto viewFactory = mv::plugins().getPluginFactory("Channel View JS");
        if (viewFactory) {
            for (auto plugin : mv::plugins().getPluginsByFactory(viewFactory)) {
                if (plugin->getGuiName() == _linkChannelViewAction.getCurrentText()) {
                    _linkedChannelView = plugin;
                    return;
                }
            }
        }
        _linkedChannelView = nullptr;
    });
    scanChannelViews();

    // update data when data set changed
    // connect(&_currentDataSet, &Dataset<Points>::dataChanged, this, [this]() {
    //     convertDataAndUpdateChart();
    //     if (_linkedChannelView) {
    //         auto dataPickerAction = dynamic_cast<DatasetPickerAction*>(_linkedChannelView->findChildByPath("Current dataset"));
    //         if (_currentDataSet.isValid()) {
    //             dataPickerAction->setCurrentDataset(_currentDataSet);
    //         }
    //     }
    // });
    connect(&_currentDataSet, &Dataset<Points>::dataSelectionChanged, this, [this]() {
        if (_clusterDataset.isValid() && !_resotreROI && !_changeStatistics) {
            // mv::data().removeDataset(_clusterDataset);
            _clusterDataset = mv::Dataset<Clusters>(nullptr);
        }
        convertDataAndUpdateChart();
        _resotreROI = false;
        _changeStatistics = false;
    });


    connect(&_statisticsAction.getStatisticsAction(), &OptionAction::currentIndexChanged, this, [this]() {
        if (_currentSubset) {
            _currentDataSet->setSelectionIndices(_currentSubset->getIndices());
            _lockSubset = true;
            _changeStatistics = true;
            events().notifyDatasetDataSelectionChanged(_currentDataSet);
        }
        else convertDataAndUpdateChart();
    });

    connect(&_statisticsAction.getRelativeMeanTreeAction(), &DecimalAction::valueChanged, this, [this]() {
        auto root = _currentSubset;
        if (root) {
            root = _currentSubset->getRoot();
        }
        QVariantMap rootData = createHierarchyMap(root);
        emit _chartWidget->getCommunicationObject().qt_js_setTreeData(rootData);
    });
    connect(&_statisticsAction.getMeanValueAction(), &DecimalAction::valueChanged, this, &XRFAnalysisPlugin::updateThreshold);
    connect(&_statisticsAction.getRelativeMeanValueAction(), &DecimalAction::valueChanged, this, &XRFAnalysisPlugin::updateThreshold);
    connect(&_statisticsAction.getVarianceAction(), &DecimalAction::valueChanged, this, &XRFAnalysisPlugin::updateThreshold);
    connect(&_statisticsAction.getMADAction(), &DecimalAction::valueChanged, this, &XRFAnalysisPlugin::updateThreshold);
    connect(&_statisticsAction.getNumberOfPeaksAction(), &IntegralAction::valueChanged, this, &XRFAnalysisPlugin::updateThreshold);
    connect(&_statisticsAction.getLogLikelihoodAction(), &DecimalAction::valueChanged, this, &XRFAnalysisPlugin::updateThreshold);

    connect(&_addSubsetAction, &TriggerAction::triggered, this, [this]() {
        if (!_currentSubset) addSubset();
        if (!_currentSubset) return;   // addSubset() bails when no dataset is loaded
        _clusterDataset = mv::data().createDataset<Clusters>("Cluster", _currentSubset->getName(), _currentDataSet);

        // Tag the ROI with the cluster set it owns and make that set self-describing so it
        // can be re-applied to any view (or restored from a project) on its own.
        _currentSubset->setClusterSetId(_clusterDataset->getId());
        _currentSubset->setClusters(_clusterDataset);
        writeClusterSetMetadata(_clusterDataset, _currentSubset);

        events().notifyDatasetDataChanged(_clusterDataset);
        _lockSubset = true;
        convertDataAndUpdateChart();
    });

    // Update the selection (coming from PCP) in core
    // connect(&_chartWidget->getCommunicationObject(), &ChartCommObject::passSelectionToCore, this, &XRFAnalysisPlugin::publishSelection);

    connect(&_chartWidget->getCommunicationObject(), &ChartCommObject::passFocusingElementToCore, this, &XRFAnalysisPlugin::calculateFocusingElementDetail);
    // connect(&_chartWidget->getCommunicationObject(), &ChartCommObject::passDblClickSplit, this, &XRFAnalysisPlugin::splitGaussians);
    connect(&_chartWidget->getCommunicationObject(), &ChartCommObject::passNodeId, this, [this](const QVariantMap& data) {
        int subsetId = data["id"].toInt();
        _clusterDataset = mv::Dataset<Clusters>(nullptr);
        for (auto subset: _subsetModel->getSubsets()) {
            if (subset->getId() == subsetId) {
                _currentDataSet->setSelectionIndices(subset->getIndices());
                events().notifyDatasetDataSelectionChanged(_currentDataSet);
                _lockSubset = true;
                _currentSubset = subset;
                return;
            }
        }
    });
    connect(&_chartWidget->getCommunicationObject(), &ChartCommObject::passSplitCuts, this, &XRFAnalysisPlugin::splitCuts);
    connect(&_chartWidget->getCommunicationObject(), &ChartCommObject::passPreviewSplits, this, &XRFAnalysisPlugin::previewSplits);
    connect(&_chartWidget->getCommunicationObject(), &ChartCommObject::passNoSplitsSignal, this, [this]() {
        if (_clusterDataset.isValid()) {
            // mv::data().datasetAboutToBeRemoved(_clusterDataset);
            // mv::data().removeDataset(_clusterDataset);
            
            // if (_clusterDataset.isValid()) _clusterDataset->setGuiName("tmp");
            // _clusterDataset = mv::Dataset<Clusters>(nullptr);
        }
    });
    // connect(&_chartWidget->getCommunicationObject(), &ChartCommObject::passCompareClustersSignal, this, &XRFAnalysisPlugin::compareClusters);
    connect(&_chartWidget->getCommunicationObject(), &ChartCommObject::passMatchingElements, this, [this](const QVariantMap& data) {
        if (_currentSubset == nullptr) return;
        auto root = _currentSubset->getRoot();
        root->setMatchingElements(data["elements"]);
    });
    
    // addNotification(getExampleNotificationMessage());
}

void XRFAnalysisPlugin::loadData(const mv::Datasets &datasets)
{
    // Exit if there is nothing to load
    if (datasets.isEmpty())
        return;

    if (datasets.first()->getDataType() == ClusterType) {
        // A cluster set is an independent entity: rebuild its ROI/subset subtree from the
        // Clusters dataset itself. applyClusterSet loads the parent points dataset if needed.
        applyClusterSet(mv::Dataset<Clusters>(datasets.first()));
        return;
    }

    qDebug() << "XRFAnalysisPlugin::loadData: Load data set from ManiVault core";

    // Load the first dataset, changes to _currentDataSet are connected with convertDataAndUpdateChart
    _currentDataSet = datasets.first();
    _numOfChannels = _currentDataSet->getNumDimensions();
    _quantiles = std::vector<std::vector<float>>(_numOfChannels);
    _channelMaxima = std::vector<float>(_numOfChannels);
    _channelMinima = std::vector<float>(_numOfChannels);
    _channelMean = std::vector<float>(_numOfChannels);
    auto channelNames = _currentDataSet->getDimensionNames();
    int size = _currentDataSet->getNumPoints();
    int stripe = size / (_quantileGroups+1);

    // Read the dataset on the GUI thread (datasets must not be touched from worker threads),
    // then run the sort/quantile computation in parallel on the extracted buffers.
    std::vector<std::vector<float>> channelData(_numOfChannels);
    for (int channelId = 0; channelId < _numOfChannels; channelId++) {
        _currentDataSet->extractDataForDimension(channelData[channelId], channelId);
        QString channelName = cutName(channelNames[channelId]);
        _channel_ID_map.insert({channelName, channelId});
    }

    std::vector<QFuture<void>> futureVector(_numOfChannels);
    for (int channelId = 0; channelId < _numOfChannels; channelId++) {
        futureVector[channelId] = QtConcurrent::run([this, channelId, stripe, size, &channelData]() {
            auto& data = channelData[channelId];
            std::sort(data.begin(), data.end());

            std::vector<float> quantile(_quantileGroups);
            for (int i=0; i<_quantileGroups; i++) {
                quantile[i] = data[(i+1)*stripe];
            }
            _quantiles[channelId].assign(quantile.begin(), quantile.end());

            _channelMaxima[channelId] = data[size-1];
            _channelMinima[channelId] = data[0];
            _channelMean[channelId] = (size==0)? 0.0 :  std::reduce(data.begin(), data.end()) / size;
        });
    }
    for (int channelId = 0; channelId < _numOfChannels; channelId++) {
        futureVector[channelId].waitForFinished();
    }

    QVariantList channels;
    for (auto channel: channelNames) channels.append(cutName(channel));
    emit _chartWidget->getCommunicationObject().qt_js_setChannelInfo(channels);
    events().notifyDatasetDataChanged(_currentDataSet);

    // Hide the drop indicator when data is set programmatically (project restore / right-click create),
    // matching what the drag-and-drop callback does.
    if (_dropWidget) _dropWidget->setShowDropIndicator(false);
}

void XRFAnalysisPlugin::updateThreshold()
{
    if (!_currentDataSet.isValid())
        return;

    float threshold;
    int type = _statisticsAction.getStatisticsAction().getCurrentIndex();
    if (type == 0)
    {
        threshold = _statisticsAction.getMeanValueAction().getValue();
    }
    else if (type == 1)
    {
        threshold = _statisticsAction.getRelativeMeanValueAction().getValue();
    }
    else if (type == 2)
    {
        threshold = _statisticsAction.getVarianceAction().getValue();
    }
    else if (type == 3)
    {
        threshold = _statisticsAction.getMADAction().getValue();
    }
    else if (type == 4)
    {
        threshold = _statisticsAction.getNumberOfPeaksAction().getValue();
    }
    else if (type == 5) {
        threshold = _statisticsAction.getLogLikelihoodAction().getValue();
    }
    QVariant statisticsType(type);
    QVariant thresholdVariant(threshold);
    QVariantList toJs;
    toJs.append(statisticsType);
    toJs.append(thresholdVariant);
    emit _chartWidget->getCommunicationObject().qt_js_setThreshold(toJs);
}

void XRFAnalysisPlugin::addSubset()
{
    if (!_currentDataSet.isValid())
        return;

    auto subset = new Subset(&_functionWidgetAction.getEditSubsetsAction(), "Subset setting", subsetUniqueID);
    subset->initialize(this);
    // subset->setVisibility(true);
    auto rng = QRandomGenerator::global();
    subset->setColor(QColor::fromHsl(rng->bounded(360), rng->bounded(150, 255), rng->bounded(100, 200)));
    subset->setName("ROI_" + QString::number(subsetUniqueID));
    subsetUniqueID++;
    subset->setIndices(_currentDataSet->getSelectionIndices());
    _subsetModel->addSubset(subset);
    _currentSubset = subset;
    // convertDataAndUpdateChart();
}

void XRFAnalysisPlugin::normalize(std::vector<float>& arr, float min, float max) {
    #pragma omp parallel for
    for (int i=0; i<arr.size(); i++) {
        arr[i] = (arr[i] - min) / (max - min);
    }
}

void XRFAnalysisPlugin::convertDataAndUpdateChart()
{
    if (!_lockSubset) _currentSubset = nullptr;
    _lockSubset = false;

    if (!_currentDataSet.isValid())
        return;


    // convert data from ManiVault PointData to a JSON structure
    QVariantList subsets;
    QVariantMap subset;

    subset.clear();
    subset["subset"] = "Selection";
    subset["id"] = -1;
    QVariantList values;
    auto selectionIndices = _currentDataSet->getSelectionIndices();
    int selectionSize = _currentDataSet->getSelectionSize();

    auto statisticsType = _statisticsAction.getStatisticsAction().getCurrentIndex();
    for (int channelId = 0; channelId < _numOfChannels; channelId++)
    {
        QVariantMap elementValue;
        elementValue["element"] = cutName(_currentDataSet->getDimensionNames()[channelId]);
        std::vector<float> data;
        data.resize(selectionSize);
        _currentDataSet->populateDataForDimensions(data, std::vector<int>{channelId}, selectionIndices);


        if (statisticsType == 0)
        {
            float avg = meanCalculation(data);
            avg = (avg - _channelMinima[channelId]) / (_channelMaxima[channelId] - _channelMinima[channelId]);
            
            if (_channelMaxima[channelId] == _channelMinima[channelId]) avg = 0.0;
            elementValue["value"] = avg;
        }
        else if (statisticsType == 1) {
            float avg = meanCalculation(data);
            float avgAll = _channelMean[channelId];

            avg = (avg - _channelMinima[channelId]) / (_channelMaxima[channelId] - _channelMinima[channelId]);

            avgAll = (avgAll - _channelMinima[channelId]) / (_channelMaxima[channelId] - _channelMinima[channelId]);
            
            if (_channelMaxima[channelId] == _channelMinima[channelId]) avg = 0.0;
            elementValue["value"] = avg - avgAll;
        }
        else if (statisticsType == 2) {
            // variance
            normalize(
                data, 
                _channelMinima[channelId], 
                _channelMaxima[channelId]
            );
            float avg = meanCalculation(data);

            #pragma omp parallel for
            for (int i=0; i<selectionSize; i++) {
                data[i] = (data[i] - avg) * (data[i] - avg);
            }

            elementValue["value"] = (selectionSize > 1)? std::reduce(data.begin(), data.end()) / (selectionSize-1) : 0.0;
        }
        else if (statisticsType == 3) {
            // mad
            if (selectionSize == 0) {
                elementValue["value"] = 0.0;
                continue;
            }
            normalize(
                data, 
                _channelMinima[channelId], 
                _channelMaxima[channelId]
            );
            std::sort(data.begin(), data.end());
            float median = data[selectionSize>>1];

            #pragma omp parallel for
            for (int i=0; i<selectionSize; i++) {
                float diff = data[i] - median;
                data[i] = (diff < 0.0)? -diff : diff;
            }

            std::sort(data.begin(), data.end());
            elementValue["value"] = data[selectionSize>>1];
        }
        else if (statisticsType == 4)
        {
            auto histogram = histogramCalculation(
                data, 
                _channelMinima[channelId], 
                _channelMaxima[channelId], 
                HISTOGRAM_RESOLUTION, 
                -1
            );
            int peaksCount = numberOfPeaksCalculation(histogram);

            elementValue["value"] = peaksCount;
        }
        else if (statisticsType == 5) {
            GMM gmm(data);
            gmm.gmm(1);
            elementValue["value"] = -gmm.getLogLikelihood(1) / data.size();
        }

        values.append(elementValue);
    }
    subset["values"] = values;
    subsets.append(subset);


    auto root = _currentSubset;
    if (root) {
        root = _currentSubset->getRoot();
    }
    QVariantMap rootData = createHierarchyMap(root);
    emit _chartWidget->getCommunicationObject().qt_js_setFocusNodeId(_currentSubset? _currentSubset->getId() : QVariant());
    emit _chartWidget->getCommunicationObject().qt_js_setTreeData(rootData);
    emit _chartWidget->getCommunicationObject().qt_js_setMatchingElements(_currentSubset? _currentSubset->getRoot()->getMatchingElements() : QVariant());
    
    updateThreshold();
    //qDebug() << "setandplot: " <<  QJsonDocument::fromVariant(subsets);
    emit _chartWidget->getCommunicationObject().qt_js_setDataAndPlotInJS(subsets);
}

// void XRFAnalysisPlugin::compareClusters() {
//     if (!_clusterDataset.isValid()) return;
//     int subsetSize = _currentDataSet->getSelectionSize();
//     int numberOfSplits = _clusterDataset->getClusters().size();
    
//     QVariantList splits;
    
//     std::vector<float> varList(_numOfChannels);

//     // std::vector<QFuture<void>> futureVector(_numOfChannels);
//     std::vector<QVariantMap> resultVector(_numOfChannels);
//     for (int channelId = 0; channelId < _numOfChannels; channelId++) {
//         // auto future = QtConcurrent::run([this, channelId, numberOfSplits, &resultVector, &varList, &varCalculation]() {
//             QVariantMap split;
//             split["element"] = cutName(_currentDataSet->getDimensionNames()[channelId]);
//             float min = _channelMinima[channelId];
//             float max = _channelMaxima[channelId];
    
//             QVariantList values;
//             std::vector<float> avgList;
            
//             for (int childId=0; childId<numberOfSplits; childId++) {
//                 auto cluster = _clusterDataset->getClusters()[childId];
//                 auto childIndices = cluster.getIndices();
//                 int splitSize = childIndices.size();
//                 QVariantMap splitValue;
//                 splitValue["split"] = cluster.getName();
//                 std::vector<float> data(splitSize);
//                 _currentDataSet->populateDataForDimensions(data, std::vector<int>{channelId}, childIndices);

//                 // box plot statistics
//                 std::sort(data.begin(), data.end());
//                 float q0 = (splitSize==0)? 0.0 : data[0];
//                 float q1 = (splitSize==0)? 0.0 : data[splitSize / 4];
//                 float q2 = (splitSize==0)? 0.0 : data[splitSize / 2];
//                 float q3 = (splitSize==0)? 0.0 : data[(splitSize*3) / 4];
//                 float q4 = (splitSize==0)? 0.0 : data[splitSize-1];
    
//                 float avg = meanCalculation(data);
//                 float range = max - min;
//                 avg = (avg - min) / (max - min);
//                 if (max == min) avg = 0.0;
//                 splitValue["value"] = avg;
//                 splitValue["q0"] = (q0 - min) / range;
//                 splitValue["q1"] = (q1 - min) / range;
//                 splitValue["q2"] = (q2 - min) / range;
//                 splitValue["q3"] = (q3 - min) / range;
//                 splitValue["q4"] = (q4 - min) / range;
//                 avgList.push_back(avg);
//                 values.append(splitValue);
//             }
//             split["values"] = values;
//             varList[channelId] = varCalculation(avgList);
//             resultVector[channelId] = split;
//         // });
//         // futureVector[channelId] = future;
//     }
//     // for (int channelId = 0; channelId < _numOfChannels; channelId++) {
//     //     futureVector[channelId].waitForFinished();
//     // }
//     for (int channelId = 0; channelId < _numOfChannels; channelId++) {
//         splits.append(resultVector[channelId]);
//     }

//     std::vector<int> sortedIndices(_numOfChannels);
//     std::iota(sortedIndices.begin(), sortedIndices.end(), 0);
//     std::sort(sortedIndices.begin(), sortedIndices.end(), [varList](int i, int j) {
//         return varList[i] > varList[j];
//     });

//     QVariantList splitsSorted;
//     int cnt = 0;
//     for (int idx: sortedIndices) {
//         if (cnt++ > 10) break;
//         splitsSorted.append(splits[idx]);
//     }

//     // if (_linkedChannelView) {
//     //     auto dataPickerAction = dynamic_cast<DatasetPickerAction*>(_linkedChannelView->findChildByPath("Cluster dataset"));
//     //     dataPickerAction->setCurrentDataset(_clusterDataset);
//     // }

//     emit _chartWidget->getCommunicationObject().qt_js_setPreviewSplits(splitsSorted);
// }

void XRFAnalysisPlugin::previewSplits(const QVariantMap& cutData) {
    if (!_clusterDataset.isValid()) return;
    auto splitElementName = cutData["element"].toString();
    auto cuts = cutData["cuts"].toList();
    int channelId = _channel_ID_map[splitElementName];

    if (cuts.count() == 0) {
        if (!_clusterDataset.isValid()) {
            // auto clusterName = (_currentSubset == nullptr)? QString("ROI_" + QString::number(subsetUniqueID)) : _currentSubset->getName();
            // _clusterDataset = mv::data().createDataset<Clusters>("Cluster", clusterName, _currentDataSet);
        }
        else {
            _clusterDataset->getClusters() = QVector<Cluster>();
            events().notifyDatasetDataChanged(_clusterDataset);
        }
        return;
    }

    _cuts.clear();
    for (auto it: cuts) {
        float cut = it.toFloat();
        // cut = _channelMinima[channelId] + cut * (_channelMaxima[channelId] - _channelMinima[channelId]);

        _cuts.push_back(cut);
    }
    int numberOfSplits = _cuts.size() + 1;
    
    QVariantList splits;
    QVariantMap split;
    

    auto subsetIndices = _currentDataSet->getSelectionIndices();
    int subsetSize = subsetIndices.size();

    std::vector<float> dataFull;
    _currentDataSet->extractDataForDimension(dataFull, channelId);

    std::vector<std::vector<uint32_t>> splitIndicesVector(numberOfSplits);
    for (int splitId = 0; splitId < numberOfSplits; splitId++) {
        splitIndicesVector[splitId].reserve(subsetSize);
    }
    for (auto index: subsetIndices) {
        float val = dataFull[index];
        for (int splitId=0; splitId<numberOfSplits-1; splitId++) {
            if (val <= _cuts[splitId]) {
                splitIndicesVector[splitId].push_back(index);
                break;
            }
            if (val > _cuts[numberOfSplits-2]) {
                splitIndicesVector[numberOfSplits-1].push_back(index);
                break;
            }
        }
    }

    // if (!_clusterDataset.isValid()) {
    //     auto clusterName = (_currentSubset == nullptr)? QString("ROI_" + QString::number(subsetUniqueID)) : _currentSubset->getName();
    //     _clusterDataset = mv::data().createDataset<Clusters>("Cluster", clusterName, _currentDataSet);
    // }
    
    int startingId = subsetUniqueID;
    _clusterDataset->getClusters() = QVector<Cluster>();
    for (int splitId = 0; splitId < numberOfSplits; splitId++) {
        Cluster cluster;
        cluster.setName(splitElementName + QString::number(startingId+splitId));
        cluster.setColor(QColor(palette[splitId]));
        cluster.setIndices(splitIndicesVector[splitId]);

        _clusterDataset->addCluster(cluster);
    }
    _currentSubset->setClusters(_clusterDataset);
    bool mouseRelease = cutData["mouseRelease"].toBool();
    auto now = std::chrono::system_clock::now();
    auto dur = std::chrono::duration_cast<std::chrono::milliseconds>(now - lastUpdate).count();
    // if (dur > 150 || mouseRelease) {
        events().notifyDatasetDataChanged(_clusterDataset);
        lastUpdate = std::chrono::system_clock::now();
    // }
}

void XRFAnalysisPlugin::splitCuts(const QVariantMap& cutData) {
    if (!_clusterDataset.isValid()) return;
    auto splitElementName = cutData["element"].toString();
    auto cuts = cutData["cuts"].toList();
    int channelId = _channel_ID_map[splitElementName];

    if (cuts.count() == 0) return;

    _cuts.clear();
    for (auto it: cuts) {
        float cut = it.toFloat();
        // cut = _channelMinima[channelId] + cut * (_channelMaxima[channelId] - _channelMinima[channelId]);

        _cuts.push_back(cut);
    }
    int numberOfSplits = _cuts.size() + 1;
    
    QVariantList splits;
    QVariantMap split;
    

    auto subsetIndices = _currentDataSet->getSelectionIndices();
    int subsetSize = subsetIndices.size();

    std::vector<float> dataFull;
    _currentDataSet->extractDataForDimension(dataFull, channelId);

    std::vector<std::vector<uint32_t>> splitIndicesVector(numberOfSplits);
    for (int splitId = 0; splitId < numberOfSplits; splitId++) {
        splitIndicesVector[splitId].reserve(subsetSize);
    }
    for (auto index: subsetIndices) {
        float val = dataFull[index];
        for (int splitId=0; splitId<numberOfSplits-1; splitId++) {
            if (val <= _cuts[splitId]) {
                splitIndicesVector[splitId].push_back(index);
                break;
            }
            if (val > _cuts[numberOfSplits-2]) {
                splitIndicesVector[numberOfSplits-1].push_back(index);
                break;
            }
        }
    }

    for (int channelId = 0; channelId < _numOfChannels; channelId++) {
        split.clear();
        split["element"] = cutName(_currentDataSet->getDimensionNames()[channelId]);

        float min = std::numeric_limits<float>::infinity();
        float max = -std::numeric_limits<float>::infinity();
        std::vector<float> dataSubset(subsetSize);
        _currentDataSet->populateDataForDimensions(dataSubset, std::vector<int>{channelId}, subsetIndices);
        for (auto val: dataSubset) {
            min = (min > val) ? val : min;
            max = (max < val) ? val : max;
        }
        QVariantList values;
        for (int splitId=0; splitId<numberOfSplits; splitId++) {
            const auto& splitIndices = splitIndicesVector[splitId];
            int splitSize = splitIndices.size();
            QVariantMap splitValue;
            splitValue["split"] = splitElementName + QString::number(splitId);
            std::vector<float> data;
            data.resize(splitSize);
            _currentDataSet->populateDataForDimensions(data, std::vector<int>{channelId}, splitIndices);

            float avg = meanCalculation(data);
            avg = (avg - min) / (max - min);
            if (max == min) avg = 0.0;
            splitValue["value"] = avg;

            values.append(splitValue);
        }
        split["values"] = values;
        splits.append(split);
    }

    if (_currentSubset) {
        // Properly remove the previous split children from the model and delete them
        // (they used to be merely detached, leaking rows and leaving dangling pointers).
        for (auto child: _currentSubset->getChildren()) {
            _subsetModel->removeSubset(child);
            child->deleteLater();
        }
        _currentSubset->getChildren().clear();
    }

    // auto newClusterDataset = mv::data().createDataset<Clusters>("Cluster", _clusterDataset->getGuiName(), _currentDataSet);
    _clusterDataset->getClusters() = QVector<Cluster>();
    for (int splitId=0; splitId<numberOfSplits; splitId++) {
        if (_currentSubset == nullptr) this->addSubset();

        auto subset = new Subset(&_functionWidgetAction.getEditSubsetsAction(), "Subset setting", subsetUniqueID);
        subset->initialize(this);
        auto rng = QRandomGenerator::global();
        auto color = QColor::fromHsl(rng->bounded(360), rng->bounded(150, 255), rng->bounded(100, 200));
        // subset->setColor(color);
        subset->setColor(palette[splitId]);
        subset->setName(splitElementName + QString::number(subsetUniqueID));
        subsetUniqueID++;
        subset->setIndices(splitIndicesVector[splitId]);
        subset->setChannelId(channelId);

        Cluster cluster;
        cluster.setName(subset->getName());
        cluster.setColor(subset->getColorAction().getColor());
        cluster.setIndices(subset->getIndices());
        _clusterDataset->addCluster(cluster);

        // update cluster's color in data hierarchy
        // for (auto cluster: _clusterDataset->getClusters()) {
        //     if (cluster.getName() == subset->getName()) {
        //         qDebug() << "before: " << cluster.getColor();
        //         cluster.setColor(color);
        //         qDebug() << "after: " << cluster.getColor();
        //         break;
        //     }
        // }
        

        std::vector<float> data;
        data.resize(splitIndicesVector[splitId].size());
        _currentDataSet->populateDataForDimensions(data, std::vector<int>{channelId}, splitIndicesVector[splitId]);
        subset->setMean(meanCalculation(data));
        subset->setStd(sdCalculation(data));
        // subset->setWeight(w[splitId]);

        // set current selection as ROI
        _currentSubset->addChild(subset);

        _subsetModel->addSubset(subset);
    }
    _currentSubset->setClusters(_clusterDataset);
    _currentSubset->setCuts(_cuts);
    _currentSubset->setCutChannelId(channelId);

    // Tag the whole subtree with the owning cluster set and persist the ROI metadata so the
    // set stays self-describing (re-appliable to any view, restorable from a project).
    _currentSubset->setIndices(subsetIndices);   // ROI population == union of the splits
    _currentSubset->setClusterSetId(_clusterDataset->getId());
    for (auto child : _currentSubset->getChildren())
        child->setClusterSetId(_clusterDataset->getId());
    writeClusterSetMetadata(_clusterDataset, _currentSubset);

    // mv::data().removeDataset(_clusterDataset);
    // _clusterDataset = newClusterDataset;
    // mv::events().notifyDatasetDataChanged(_clusterDataset);

    events().notifyDatasetDataChanged(_clusterDataset);
    _clusterDataset = mv::Dataset<Clusters>(nullptr);

    auto root = _currentSubset->getRoot();
    QVariantMap rootData = createHierarchyMap(root, _currentSubset->getId());
    emit _chartWidget->getCommunicationObject().qt_js_setTreeData(rootData);
}

// void XRFAnalysisPlugin::splitGaussians(const QVariantMap& clicked) {
//     return;
//     auto splitElementName = clicked["element"].toString();
//     int channelId = _channel_ID_map[splitElementName];
//     int subsetId = clicked["subsetId"].toInt();
//     qDebug() << "qt double click on " << splitElementName;

//     std::vector<uint> selectionIndices;
//     int selectionSize;
//     if (subsetId < 0) {
//         selectionIndices = _currentDataSet->getSelectionIndices();
//         selectionSize = _currentDataSet->getSelectionSize();
//     }
//     else {
//         for (auto subsetIt: _subsetModel->getSubsets()) {
//             if (subsetIt->getId() == subsetId) {
//                 selectionIndices = subsetIt->getIndices();
//                 selectionSize = selectionIndices.size();
//             }
//         }
//     }

//     QVariantMap gaussians;
//     QVariantList means, sigmas, weights;
//     gaussians["means"] = means;
//     gaussians["sigmas"] = sigmas;
//     gaussians["weights"] = weights;

//     std::vector<float> dataSelection;
//     dataSelection.resize(selectionSize);
//     _currentDataSet->populateDataForDimensions(dataSelection, std::vector<int>{channelId}, selectionIndices);

//     int bestFit = 2;
//     GMM gmm(dataSelection);
//     gmm.gmm(bestFit);

//     qDebug() << "best fit: " << bestFit;
//     auto m = gmm.getMeans(bestFit);
//     auto s = gmm.getSigmas(bestFit);
//     auto w = gmm.getWeights(bestFit);
//     for (int i=0; i<bestFit; i++) {
//         means.append(m[i]);
//         sigmas.append(s[i]);
//         weights.append(w[i]);
//     }
//     gaussians["means"] = means;
//     gaussians["sigmas"] = sigmas;
//     gaussians["weights"] = weights;
//     gmm.calculateCuts(bestFit);
//     _cuts = gmm.getCuts();
//     // emit _chartWidget->getCommunicationObject().qt_js_setGaussians(gaussians);
    
//     int numberOfSplits = _cuts.size() + 1;
    
//     QVariantList splits;
//     QVariantMap split;
    

//     auto subsetIndices = _currentDataSet->getSelectionIndices();
//     if (subsetId >= 0) {
//         for (auto subsetIt: _subsetModel->getSubsets()) {
//             if (subsetIt->getId() == subsetId) {
//                 subsetIndices = subsetIt->getIndices();
//                 break;
//             }
//         }
//     }
//     int subsetSize = subsetIndices.size();

//     std::vector<float> dataFull;
//     _currentDataSet->extractDataForDimension(dataFull, channelId);

//     std::vector<std::vector<uint32_t>> splitIndicesVector(numberOfSplits);
//     for (int splitId = 0; splitId < numberOfSplits; splitId++) {
//         splitIndicesVector[splitId].reserve(subsetSize);
//     }
//     for (auto index: subsetIndices) {
//         float val = dataFull[index];
//         for (int splitId=0; splitId<numberOfSplits-1; splitId++) {
//             if (val < _cuts[splitId]) {
//                 splitIndicesVector[splitId].push_back(index);
//                 break;
//             }
//             else if (val >= _cuts[numberOfSplits-2]) {
//                 splitIndicesVector[numberOfSplits-1].push_back(index);
//                 break;
//             }
//         }
//     }

//     for (int channelId = 0; channelId < _numOfChannels; channelId++) {
//         split.clear();
//         split["element"] = cutName(_currentDataSet->getDimensionNames()[channelId]);

//         float min = std::numeric_limits<float>::infinity();
//         float max = -std::numeric_limits<float>::infinity();
//         std::vector<float> dataSubset(subsetSize);
//         _currentDataSet->populateDataForDimensions(dataSubset, std::vector<int>{channelId}, subsetIndices);
//         for (auto val: dataSubset) {
//             min = (min > val) ? val : min;
//             max = (max < val) ? val : max;
//         }
//         QVariantList values;
//         for (int splitId=0; splitId<numberOfSplits; splitId++) {
//             const auto& splitIndices = splitIndicesVector[splitId];
//             int splitSize = splitIndices.size();
//             QVariantMap splitValue;
//             splitValue["split"] = splitElementName + QString::number(splitId);
//             std::vector<float> data;
//             data.resize(splitSize);
//             _currentDataSet->populateDataForDimensions(data, std::vector<int>{channelId}, splitIndices);

//             float avg = meanCalculation(data);
//             avg = (avg - min) / (max - min);
//             if (max == min) avg = 0.0;
//             splitValue["value"] = avg;

//             values.append(splitValue);
//         }
//         split["values"] = values;
//         splits.append(split);
//     }

//     if (_currentSubset) {
//         for (auto child: _currentSubset->getChildren()) {
//             child->setParent(nullptr);
//         }
//         _currentSubset->getChildren().clear();
//     }
//     for (int splitId=0; splitId<numberOfSplits; splitId++) {
//         if (_currentSubset == nullptr) this->addSubset();

//         auto subset = new Subset(&_functionWidgetAction.getEditSubsetsAction(), "Subset setting", subsetUniqueID);
//         subset->initialize(this);
//         // subset->setVisibility(true);
//         auto rng = QRandomGenerator::global();
//         subset->setColor(QColor::fromHsl(rng->bounded(360), rng->bounded(150, 255), rng->bounded(100, 200)));
//         subset->setName(splitElementName + QString::number(subsetUniqueID));
//         subsetUniqueID++;
//         subset->setIndices(splitIndicesVector[splitId]);
//         subset->setChannelId(channelId);
//         subset->setMean(m[splitId]);
//         subset->setStd(s[splitId]);
//         subset->setWeight(w[splitId]);

//         // set current selection as ROI
//         _currentSubset->addChild(subset);

//         _subsetModel->addSubset(subset);
//     }

//     auto root = _currentSubset->getRoot();
//     QVariantMap rootData = createHierarchyMap(root);
//     emit _chartWidget->getCommunicationObject().qt_js_setTreeData(rootData);

//     // emit _chartWidget->getCommunicationObject().qt_js_setSplits(splits);
// }

QVariantMap XRFAnalysisPlugin::createHierarchyMap(Subset* node, int newParent) {
    QVariantMap nodeData;
    if (node == nullptr) return nodeData;
    nodeData["name"] = node->getName();
    nodeData["id"] = node->getId();
    nodeData["color"] = node->getColorAction().getColor().name();
    nodeData["mean"] = node->getMean();
    nodeData["std"] = node->getStd();
    nodeData["weight"] = node->getWeight();
    if (node->getId() == newParent) nodeData["newParent"] = true;
    else nodeData["newParent"] = false;

    // high value elements for this subset
    if (node->getParent() != nullptr) {
        Subset* parent = node->getParent();
        std::vector<float> relativeMean(_numOfChannels);

        // Read the dataset on the GUI thread, then compute the relative means in parallel.
        std::vector<std::vector<float>> nodeChannelData(_numOfChannels), parentChannelData(_numOfChannels);
        for (int channelId = 0; channelId < _numOfChannels; channelId++) {
            nodeChannelData[channelId].resize(node->getSubsetSize());
            _currentDataSet->populateDataForDimensions(nodeChannelData[channelId], std::vector<int>{channelId}, node->getIndices());
            parentChannelData[channelId].resize(parent->getSubsetSize());
            _currentDataSet->populateDataForDimensions(parentChannelData[channelId], std::vector<int>{channelId}, parent->getIndices());
        }

        std::vector<QFuture<void>> futureVector(_numOfChannels);
        for (int channelId = 0; channelId < _numOfChannels; channelId++) {
            futureVector[channelId] = QtConcurrent::run([this, channelId, &relativeMean, &nodeChannelData, &parentChannelData]() {
                float avg = meanCalculation(nodeChannelData[channelId]);
                float avgAll = meanCalculation(parentChannelData[channelId]);
                // float avgAll = _channelMean[channelId];

                avg = (avg - _channelMinima[channelId]) / (_channelMaxima[channelId] - _channelMinima[channelId]);

                avgAll = (avgAll - _channelMinima[channelId]) / (_channelMaxima[channelId] - _channelMinima[channelId]);

                if (_channelMaxima[channelId] == _channelMinima[channelId]) avg = 0.0;
                relativeMean[channelId] = avg - avgAll;
            });
        }
        for (int channelId = 0; channelId < _numOfChannels; channelId++) {
            futureVector[channelId].waitForFinished();
        }
        std::vector<int> sortedChannelIndices(_numOfChannels);
        std::iota(sortedChannelIndices.begin(), sortedChannelIndices.end(), 0);
        std::sort(sortedChannelIndices.begin(), sortedChannelIndices.end(), [&relativeMean](int i, int j) { 
            return relativeMean[i] > relativeMean[j];
        });
        float thres = _statisticsAction.getRelativeMeanTreeAction().getValue();
        QVariantList highConcentrations;
        int cnt = 0;
        for (auto id: sortedChannelIndices) {
            if (relativeMean[id] > thres && cnt < 4) {
                highConcentrations.push_back(cutName(_currentDataSet->getDimensionNames()[id]));
                cnt += 1;
            }
            else break;
        }
        nodeData["highConcentrations"] = highConcentrations;
    } 

    QVariantList childrenData;
    for (auto child: node->getChildren()) {
        QVariantMap childData = createHierarchyMap(child, newParent);
        childrenData.push_back(childData);
    }
    nodeData["children"] = childrenData;
    return nodeData;
}

void XRFAnalysisPlugin::calculateFocusingElementDetail(const QVariantMap &focusing)
{
    int channelId = _channel_ID_map[focusing["element"].toString()];
    int subsetId = focusing["subsetId"].toInt();
    std::vector<uint> selectionIndices;
    int selectionSize;
    if (subsetId < 0) {
        selectionIndices = _currentDataSet->getSelectionIndices();
        selectionSize = _currentDataSet->getSelectionSize();
    }
    else {
        for (auto subsetIt: _subsetModel->getSubsets()) {
            if (subsetIt->getId() == subsetId) {
                selectionIndices = subsetIt->getIndices();
                selectionSize = selectionIndices.size();
            }
        }
    }

    std::vector<float> dataSelection;
    dataSelection.resize(selectionSize);
    _currentDataSet->populateDataForDimensions(dataSelection, std::vector<int>{channelId}, selectionIndices);

    std::vector<float> dataFull;
    _currentDataSet->extractDataForDimension(dataFull, channelId);


    const auto normalizeHistogram = [](std::vector<int> &arr) -> std::vector<float>
    {
        int max = -std::numeric_limits<int>::infinity();
        for (int val : arr)
            max = std::max(max, val);
        float maxFloat = static_cast<float>(max);

        // int sum = 0;
        // for (int val: arr)
        //     sum += val;
        // float sumFloat = static_cast<float>(sum);

        int size = arr.size();
        std::vector<float> histogramNormalized(size);
        for (int i = 0; i < size; i++)
        {
            float val = static_cast<float>(arr[i]);
            histogramNormalized[i] = val / maxFloat;
        }

        return histogramNormalized;
    };

    int statisticsType = _statisticsAction.getStatisticsAction().getCurrentIndex();
    QVariantMap histogramInfo;
    QVariantList histograms_qvariant, histogramSelection_qvariant, histogramFull_qvariant;

    QVariantMap gaussians;
    QVariantList means, sigmas, weights;
    gaussians["means"] = means;
    gaussians["sigmas"] = sigmas;
    gaussians["weights"] = weights;

    float min = _channelMinima[channelId];
    float max = _channelMaxima[channelId];
    if (statisticsType == 0 || statisticsType == 1)
    {
        // avg value
        auto histogramSelection = histogramCalculation(
            dataSelection, 
            min, 
            max, 
            HISTOGRAM_RESOLUTION, 
            -1
        );
        std::vector<int> histogramFull(histogramSelection.size());
        histogramFull = histogramCalculation(
            dataFull, 
            min, 
            max, 
            HISTOGRAM_RESOLUTION
        );
        for (const auto &i : normalizeHistogram(histogramSelection))
            histogramSelection_qvariant.append(QVariant(i));
        for (const auto &i : normalizeHistogram(histogramFull))
            histogramFull_qvariant.append(QVariant(i));
        
    }
    else if (statisticsType == 4) {
        // number of peaks
        auto histogramSelection = histogramCalculation(
            dataSelection, 
            min, 
            max, 
            HISTOGRAM_RESOLUTION, 
            -1
        );
        std::vector<int> histogramFull(histogramSelection.size());

        for (const auto &i : histogramSelection)
            histogramSelection_qvariant.append(QVariant(i));
        for (const auto &i : histogramFull)
            histogramFull_qvariant.append(QVariant(i));
    }
    else if (statisticsType >= 2)
    {
        // multimodal/variance
        auto histogramSelection = histogramCalculation(
            dataSelection, 
            min, 
            max, 
            HISTOGRAM_RESOLUTION, 
            -1
        );
        std::vector<int> histogramFull(histogramSelection.size());

        for (const auto &i : histogramSelection)
            histogramSelection_qvariant.append(QVariant(i));
        for (const auto &i : histogramFull)
            histogramFull_qvariant.append(QVariant(i));
    }
    
    histogramInfo["selection"] = histogramSelection_qvariant;
    histogramInfo["full"] = histogramFull_qvariant;
    histogramInfo["max"] = max;
    histogramInfo["min"] = min;
    histograms_qvariant.append(histogramSelection_qvariant);
    histograms_qvariant.append(histogramFull_qvariant);
    
    // emit _chartWidget->getCommunicationObject().qt_js_setGaussians(gaussians);
    emit _chartWidget->getCommunicationObject().qt_js_setHistograms(histogramInfo);
}

void XRFAnalysisPlugin::publishSelection(const std::vector<unsigned int> &selectedIDs)
{
    // ask core for the selection set for the current data set
    auto selectionSet = _currentDataSet->getSelection<Points>();
    auto &selectionIndices = selectionSet->indices;

    // clear the selection and add the new points
    selectionIndices.clear();
    selectionIndices.reserve(_currentDataSet->getNumPoints());
    for (const auto id : selectedIDs)
    {
        selectionIndices.push_back(id);
    }

    // notify core about the selection change
    if (_currentDataSet->isDerivedData())
        events().notifyDatasetDataSelectionChanged(_currentDataSet->getSourceDataset<DatasetImpl>());
    else
        events().notifyDatasetDataSelectionChanged(_currentDataSet);
}

QString XRFAnalysisPlugin::getCurrentDataSetID() const
{
    if (_currentDataSet.isValid())
        return _currentDataSet->getId();
    else
        return QString{};
}

QVariantMap XRFAnalysisPlugin::toVariantMap() const
{
    QVariantMap variantMap = ViewPlugin::toVariantMap();

    // Statistics settings serialize themselves as an action group
    _statisticsAction.insertIntoVariantMap(variantMap);

    // Loaded dataset (by GUID) and the running subset-id counter
    variantMap["CurrentDatasetID"] = getCurrentDataSetID();
    variantMap["SubsetUniqueID"]   = subsetUniqueID;

    // Cluster sets are independent, self-describing Clusters datasets and the subset tree is
    // derived from them. Persist only which sets are applied to this view (by GUID) and which
    // one is current — the sets themselves are serialized by the core with the project data.
    QVariantList clusterSetIds;
    QSet<QString> seen;
    for (auto subset : _subsetModel->getSubsets()) {
        if (!subset)
            continue;
        const auto id = subset->getClusterSetId();
        if (id.isEmpty() || seen.contains(id))
            continue;
        seen.insert(id);
        clusterSetIds.append(id);
    }
    variantMap["ClusterSetIDs"]       = clusterSetIds;
    variantMap["CurrentClusterSetID"] = _currentSubset ? _currentSubset->getRoot()->getClusterSetId() : QString();

    return variantMap;
}

void XRFAnalysisPlugin::fromVariantMap(const QVariantMap& variantMap)
{
    ViewPlugin::fromVariantMap(variantMap);

    // Statistics settings
    _statisticsAction.fromParentVariantMap(variantMap);

    // Restore the loaded dataset; loadData() recomputes the per-channel statistics
    const auto datasetId = variantMap.value("CurrentDatasetID").toString();
    if (!datasetId.isEmpty()) {
        auto dataset = mv::data().getDataset<Points>(datasetId);
        if (dataset.isValid())
            loadData({ dataset });
    }

    subsetUniqueID = variantMap.value("SubsetUniqueID", subsetUniqueID).toInt();

    // Defer rebuilding the cluster-set subtrees until the project is fully opened. Applying a
    // set mutates the point selection and emits data events; doing that here — while the core
    // is still deserializing datasets and other plugins — re-enters half-restored state and
    // crashes. projectOpened fires once everything is in place.
    _pendingClusterSetIds.clear();
    for (const auto& idVariant : variantMap.value("ClusterSetIDs").toList())
        _pendingClusterSetIds << idVariant.toString();
    _pendingCurrentClusterSetId = variantMap.value("CurrentClusterSetID").toString();

    // Finish restoring only once the project is fully open. Doing it now — while the core is
    // still restoring datasets and their selections — indexes not-yet-loaded point data and
    // crashes. restorePendingClusterSets applies the cluster sets (if any) and refreshes.
    connect(&mv::projects(), &mv::AbstractProjectManager::projectOpened, this,
            [this]() { restorePendingClusterSets(); }, Qt::SingleShotConnection);
}

void XRFAnalysisPlugin::restorePendingClusterSets()
{
    // Rebuild each applied cluster set's subtree from its (self-describing) Clusters dataset.
    for (const auto& id : _pendingClusterSetIds) {
        auto clusterDataset = mv::data().getDataset<Clusters>(id);
        if (clusterDataset.isValid())
            applyClusterSet(clusterDataset);
    }
    _pendingClusterSetIds.clear();

    // Restore which ROI is current (applyClusterSet leaves the last-applied one current).
    _currentSubset = nullptr;
    if (!_pendingCurrentClusterSetId.isEmpty()) {
        for (auto subset : _subsetModel->getSubsets()) {
            if (subset && subset->getParent() == nullptr && subset->getClusterSetId() == _pendingCurrentClusterSetId) {
                _currentSubset = subset;
                break;
            }
        }
    }
    _pendingCurrentClusterSetId.clear();

    if (_currentSubset && _currentDataSet.isValid()) {
        _lockSubset  = true;
        _resotreROI  = true;
        _currentDataSet->setSelectionIndices(_currentSubset->getIndices());
        events().notifyDatasetDataSelectionChanged(_currentDataSet);
    }
    else if (_currentDataSet.isValid()) {
        convertDataAndUpdateChart();
    }
}

void XRFAnalysisPlugin::writeClusterSetMetadata(mv::Dataset<Clusters> clusterData, Subset* roi)
{
    if (!clusterData.isValid() || roi == nullptr)
        return;

    clusterData->setProperty("xrf.roiName", roi->getName());
    clusterData->setProperty("xrf.roiColor", roi->getColorAction().getColor().name());
    clusterData->setProperty("xrf.cutChannelId", roi->getCutChannelId());

    QVariantList cutList;
    for (float cut : roi->getCuts())
        cutList.append(cut);
    clusterData->setProperty("xrf.cuts", cutList);

    // The ROI selection is the union of the split (cluster) indices, which are serialized with
    // the Clusters dataset itself, so we don't store it here. (A raw QByteArray property does
    // not survive the project's property serialization and comes back as out-of-range garbage.)
}

void XRFAnalysisPlugin::removeSubtreeForClusterSet(const QString& clusterSetId)
{
    if (clusterSetId.isEmpty())
        return;

    std::vector<Subset*> toRemove;
    for (auto subset : _subsetModel->getSubsets()) {
        if (subset && subset->getClusterSetId() == clusterSetId)
            toRemove.push_back(subset);
    }

    for (auto subset : toRemove) {
        _subsetModel->removeSubset(subset);
        if (_currentSubset == subset)
            _currentSubset = nullptr;
        subset->deleteLater();
    }
}

void XRFAnalysisPlugin::applyClusterSet(mv::Dataset<Clusters> clusterData)
{
    if (!clusterData.isValid())
        return;

    // A cluster set belongs to its parent points dataset; make sure that dataset is the one
    // loaded in this view (load it if this view is empty or showing something else).
    auto parentDataset = clusterData->getParent<Points>();
    if (!parentDataset.isValid())
        return;
    if (!_currentDataSet.isValid() || _currentDataSet->getId() != parentDataset->getId())
        loadData({ parentDataset });
    if (!_currentDataSet.isValid())
        return;

    const QString clusterSetId = clusterData->getId();

    // Replace any subtree previously derived from this same cluster set.
    removeSubtreeForClusterSet(clusterSetId);

    const auto& clusters = clusterData->getClusters();

    // ROI-level metadata from the self-describing set (sensible fallbacks if absent).
    const int cutChannelId = clusterData->getProperty("xrf.cutChannelId", -1).toInt();
    std::vector<float> cuts;
    for (const auto& c : clusterData->getProperty("xrf.cuts").toList())
        cuts.push_back(c.toFloat());
    const QString roiName  = clusterData->getProperty("xrf.roiName", clusterData->getGuiName()).toString();
    const QColor  roiColor = QColor(clusterData->getProperty("xrf.roiColor", QString("#808080")).toString());

    // ROI indices = union of the split (cluster) indices, which the splits partition exactly.
    // These come from the Clusters dataset, which serializes reliably (unlike a raw property).
    std::vector<std::uint32_t> roiIndices;
    for (const auto& cluster : clusters) {
        const auto& idx = cluster.getIndices();
        roiIndices.insert(roiIndices.end(), idx.begin(), idx.end());
    }

    // Build the ROI subset.
    auto roi = new Subset(&_functionWidgetAction.getEditSubsetsAction(), "Subset setting", subsetUniqueID++);
    roi->initialize(this);
    roi->setName(roiName);
    roi->setColor(roiColor);
    roi->setClusterSetId(clusterSetId);
    roi->setClusters(clusterData);
    roi->setCuts(cuts);
    roi->setCutChannelId(cutChannelId);
    roi->setIndices(roiIndices);
    _subsetModel->addSubset(roi);

    // Build one child subset per cluster (split).
    for (const auto& cluster : clusters) {
        auto child = new Subset(&_functionWidgetAction.getEditSubsetsAction(), "Subset setting", subsetUniqueID++);
        child->initialize(this);
        child->setName(cluster.getName());
        child->setColor(cluster.getColor());
        child->setClusterSetId(clusterSetId);
        child->setChannelId(cutChannelId);

        std::vector<std::uint32_t> childIndices = cluster.getIndices();
        child->setIndices(childIndices);

        if (cutChannelId >= 0 && !childIndices.empty()) {
            std::vector<float> data(childIndices.size());
            _currentDataSet->populateDataForDimensions(data, std::vector<int>{cutChannelId}, childIndices);
            child->setMean(meanCalculation(data));
            child->setStd(sdCalculation(data));
        }

        roi->addChild(child);
        _subsetModel->addSubset(child);
    }

    // Make this ROI current and refresh the chart.
    _currentSubset   = roi;
    _lockSubset      = true;
    _clusterDataset  = clusterData;
    _resotreROI      = true;
    _currentDataSet->setSelectionIndices(roiIndices);
    events().notifyDatasetDataSelectionChanged(_currentDataSet);

    if (_dropWidget)
        _dropWidget->setShowDropIndicator(false);
}

QString XRFAnalysisPlugin::cutName(const QString& input, const char delimiter)
{
    qsizetype pos = input.indexOf(delimiter);
    if (pos == -1)
        return input;

    return QStringView(input).left(pos).toString();
}

// =============================================================================
// Plugin Factory
// =============================================================================

XRFAnalysisPluginFactory::XRFAnalysisPluginFactory()
{
    setIconByName("bullseye");

    getPluginMetadata().setDescription("XRF Analysis Plugin");
    getPluginMetadata().setSummary("This plugin implements a workflow for XRF analysis.");
    getPluginMetadata().setCopyrightHolder({"Computer Graphics and Visualization - TU Delft)"});
    getPluginMetadata().setAuthors({{"C.C. Fan", {"Plugin developer", "Maintainer"}, {"TU Delft"}}});
    getPluginMetadata().setOrganizations({{"TU Delft", "Delft university of technology", "https://www.tudelft.nl/"}});
    getPluginMetadata().setLicenseText("This plugin is distributed under the [LGPL v3.0](https://www.gnu.org/licenses/lgpl-3.0.en.html) license.");
}

ViewPlugin *XRFAnalysisPluginFactory::produce()
{
    return new XRFAnalysisPlugin(this);
}

mv::DataTypes XRFAnalysisPluginFactory::supportedDataTypes() const
{
    // This example analysis plugin is compatible with points and clusters datasets
    DataTypes supportedTypes;
    supportedTypes.append(PointType);
    supportedTypes.append(ClusterType);
    return supportedTypes;
}

mv::gui::PluginTriggerActions XRFAnalysisPluginFactory::getPluginTriggerActions(const mv::Datasets &datasets) const
{
    PluginTriggerActions pluginTriggerActions;

    const auto getPluginInstance = [this]() -> XRFAnalysisPlugin *
    {
        return dynamic_cast<XRFAnalysisPlugin *>(plugins().requestViewPlugin(getKind()));
    };

    const auto numberOfDatasets = datasets.count();

    if (numberOfDatasets == 1 && PluginFactory::areAllDatasetsOfTheSameType(datasets, PointType))
    {
        auto pluginTriggerAction = new PluginTriggerAction(const_cast<XRFAnalysisPluginFactory *>(this), this, "XRF Analysis Plugin", "XRF Analysis Plugin", icon(), [this, getPluginInstance, datasets](PluginTriggerAction &pluginTriggerAction) -> void
                                                           {
                                                               for (auto dataset : datasets)
                                                                   getPluginInstance()->loadData(Datasets({dataset}));
                                                           });

        pluginTriggerActions << pluginTriggerAction;
    }

    return pluginTriggerActions;
}
