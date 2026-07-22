#pragma once

#include <ViewPlugin.h>

#include <Dataset.h>
#include <PointData/PointData.h>
#include <ClusterData/ClusterData.h>
#include <widgets/DropWidget.h>
#include <actions/HorizontalToolbarAction.h>
#include <actions/TriggerAction.h>
#include <actions/DatasetPickerAction.h>

#include <chrono>

#include <QWidget>

#include "StatisticsAction.h"
#include "FunctionWidgetAction.h"
#include "SubsetModel.h"

/** All plugin related classes are in the ManiVault plugin namespace */
using namespace mv::plugin;

/** Drop widget used in this plugin is located in the ManiVault gui namespace */
using namespace mv::gui;

/** Dataset reference used in this plugin is located in the ManiVault util namespace */
using namespace mv::util;

class ChartWidget;

/**
 * Example view JS plugin class
 * 
 * This plugin showcases how a JavaScript-based visualization can be included in ManiVault 
 * Here, we use a D3 library, but other libraries like Vega-Lite follow the same pattern
 * 
 * This project:
 *  - Sets up a WebWidget, which displays an HTML webpage
 *  - Connects selections made a D3 plot with ManiVault
 * 
 * This projects does not implement selections from ManiVault to the D3 plot,
 * but such implementation follows the same form as the data-values communication
 * between cpp and JavaScript that is used here.
 *
 * @authors C.C. Fan
 */
class XRFAnalysisPlugin : public ViewPlugin
{
    Q_OBJECT

public:
    /**
     * Constructor
     * @param factory Pointer to the plugin factory
     */
    XRFAnalysisPlugin(const PluginFactory* factory);

    /** Destructor */
    ~XRFAnalysisPlugin() override = default;
    
    /** This function is called by the core after the view plugin has been created */
    void init() override;

    /** Store a private reference to the data set that should be displayed */
    void loadData(const mv::Datasets& datasets) override;

    /** Restore the plugin state (loaded dataset, subset/ROI tree, statistics) on project load */
    void fromVariantMap(const QVariantMap& variantMap) override;

    /** Serialize the plugin state (loaded dataset, subset/ROI tree, statistics) on project save */
    QVariantMap toVariantMap() const override;

    mv::Dataset<Points> getCurrentDataset() { return _currentDataSet; };

    SubsetModel& getSubsetModel() { return *_subsetModel; };
    FunctionWidgetAction& getFunctionWidget() { return _functionWidgetAction; };
    QItemSelectionModel& getSelectionModel() { return _selectionModel; };

    void setCurrentSubset(Subset* subset) {
        _currentSubset = subset;
        _lockSubset = true;
    };
    void addSubset();

public slots:
    /** Converts ManiVault's point data to a json-like data structure that Qt can pass to the JS code */
    void convertDataAndUpdateChart();
    void updateThreshold();

    /**
     * (Re)build the ROI/subset subtree for a cluster set, deriving everything from the
     * self-describing Clusters dataset (its clusters + xrf.* properties). Works on any view
     * whose current points dataset is the cluster set's parent; loads that parent if needed.
     * Replaces any subtree previously built from the same cluster set.
     */
    void applyClusterSet(mv::Dataset<Clusters> clusterData);

private:
    /** Apply the cluster sets recorded during fromVariantMap, once the project is fully opened */
    void restorePendingClusterSets();

    /** Remove and delete every subset previously derived from the given cluster set GUID */
    void removeSubtreeForClusterSet(const QString& clusterSetId);

    /** Write the ROI-level metadata (name, color, selection, cut channel/values) that makes a
     *  Clusters dataset a self-describing cluster set, as serializable dataset properties. */
    void writeClusterSetMetadata(mv::Dataset<Clusters> clusterData, Subset* roi);

    /** Published selections received from the JS side to ManiVault's core */
    void publishSelection(const std::vector<unsigned int>& selectedIDs);
    void calculateFocusingElementDetail(const QVariantMap& data);
    // void splitGaussians(const QVariantMap& data);
    void splitCuts(const QVariantMap& data);
    void previewSplits(const QVariantMap& data);
    // void compareClusters();

    void normalize(std::vector<float>&, float, float);

    QVariantMap createHierarchyMap(Subset* node, int newParent = -1);

    QString getCurrentDataSetID() const;

    std::chrono::system_clock::time_point lastUpdate;
    
    QString cutName(const QString& input, const char delimiter = '_');


private:
    ChartWidget*            _chartWidget;       // WebWidget that sets up the HTML page
    DropWidget*             _dropWidget;        // Widget for drag and drop behavior
    mv::Dataset<Points>     _currentDataSet;    // Reference to currently shown data set
    mv::Dataset<Clusters>   _clusterDataset;

    int                     _numOfChannels {1};
    std::vector<float>      _channelMinima;
    std::vector<float>      _channelMaxima;
    std::vector<float>      _channelMean;
    std::vector<float>      _histogramsFull;
    std::vector<std::vector<int>>
                            _subsetIndices;
    std::vector<std::vector<float>>
                            _subsetValues;

    std::vector<float>      _cuts;


    std::vector<std::vector<float>>
                            _quantiles;
    int _quantileGroups {99};
    StatisticsAction        _statisticsAction;
    TriggerAction           _addSubsetAction;
    OptionAction            _linkChannelViewAction;
    mv::plugin::Plugin*     _linkedChannelView;
    HorizontalToolbarAction _primaryToolbarAction;

    std::map<QString, int>  _channel_ID_map;
    SubsetModel*            _subsetModel;
    Subset*                 _currentSubset;
    bool                    _lockSubset {false};
    bool                    _resotreROI {false};
    bool                    _changeStatistics {false};
    QItemSelectionModel     _selectionModel;
    FunctionWidgetAction    _functionWidgetAction;

    QStringList             _pendingClusterSetIds;          // cluster sets to restore after project load
    QString                 _pendingCurrentClusterSetId;    // which of them is the current ROI

    int subsetUniqueID {0};
    std::vector<QString> palette = {"#1f77b4", "#ff7f0e", "#2ca02c", "#d62728", "#9467bd", "#8c564b", "#e377c2", "#7f7f7f", "#bcbd22", "#17becf"};
};

/**
 * Example view plugin factory class
 *
 * Note: Factory does not need to be altered (merely responsible for generating new plugins when requested)
 */
class XRFAnalysisPluginFactory : public ViewPluginFactory
{
    Q_INTERFACES(mv::plugin::ViewPluginFactory mv::plugin::PluginFactory)
    Q_OBJECT
    Q_PLUGIN_METADATA(IID   "studio.manivault.XRFAnalysisPlugin"
                      FILE  "PluginInfo.json")

public:

    /** Default constructor */
    XRFAnalysisPluginFactory();

    /** Creates an instance of the example view plugin */
    ViewPlugin* produce() override;

    /** Returns the data types that are supported by the example view plugin */
    mv::DataTypes supportedDataTypes() const override;

    /**
     * Get plugin trigger actions given \p datasets
     * @param datasets Vector of input datasets
     * @return Vector of plugin trigger actions
     */
    PluginTriggerActions getPluginTriggerActions(const mv::Datasets& datasets) const override;
};
