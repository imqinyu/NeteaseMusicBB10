import bb.cascades 1.4
import bb.cascades.pickers 1.0

Page {
    id: page
    objectName: "softwareUpdatePage"
    // Keep the update pages alive until their navigation pane is destroyed.
    property bool retainOnPop: true
    property variant navigator
    property variant updater
    property Page settingsView
    property Page historyView
    property Page detailsView

    titleBar: TitleBar {
        title: qsTr("软件更新")
        scrollBehavior: TitleBarScrollBehavior.NonSticky
    }
    actionBarAutoHideBehavior: ActionBarAutoHideBehavior.HideOnScroll
    actionBarVisibility: ChromeVisibility.Overlay

    actions: [
        ActionItem {
            objectName: "checkOrDownloadAction"
            title: updater.installReady ? qsTr("安装更新")
                   : (updater.updateAvailable ? qsTr("下载更新") : qsTr("检查更新"))
            ActionBar.placement: ActionBarPlacement.Signature
            imageSource: updater.installReady || updater.updateAvailable
                         ? "asset:///icons/GridIconDownloads.png" : "asset:///icons/ic_sync.png"
            enabled: !updater.busy
            onTriggered: {
                if (updater.installReady)
                    updater.installUpdate()
                else if (updater.updateAvailable)
                    updater.downloadUpdate()
                else
                    updater.checkForUpdates()
            }
        },
        ActionItem {
            objectName: "settingsAction"
            title: qsTr("更新设置")
            ActionBar.placement: ActionBarPlacement.OnBar
            onTriggered: page.settingsView = page.navigator.pushPage(settingsPage, null, page.settingsView)
        },
        ActionItem {
            objectName: "historyAction"
            title: qsTr("更新记录")
            ActionBar.placement: ActionBarPlacement.OnBar
            imageSource: "asset:///icons/ic_status.png"
            enabled: updater.historyAvailable
            onTriggered: page.historyView = page.navigator.pushPage(historyPage, null, page.historyView)
        },
        ActionItem {
            objectName: "localBarAction"
            title: qsTr("安装本地 BAR")
            imageSource: "asset:///icons/GridIconDownloads.png"
            enabled: !updater.busy
            onTriggered: packagePicker.open()
        }
    ]

    ScrollView {
        Container {
            leftPadding: ui.du(2)
            topPadding: ui.du(2)
            rightPadding: ui.du(2)
            bottomPadding: ui.du(2)

            Label {
                text: updater.installedVersion
                textStyle.fontSize: FontSize.Large
            }
            Label {
                text: updater.buildDate
            }
            Divider {}
            Label {
                objectName: "updateStatus"
                text: updater.installing ? qsTr("正在安装更新…") :
                      updater.downloading ? qsTr("正在下载更新…") :
                      updater.preparing ? qsTr("正在校验安装包…") : updater.status
                multiline: true
            }
            ProgressIndicator {
                visible: updater.downloading || updater.installing
                fromValue: 0
                toValue: 100
                value: updater.progress
                horizontalAlignment: HorizontalAlignment.Fill
            }
            Container {
                visible: updater.updateAvailable

                Label {
                    text: updater.releaseVersion + "\n" + updater.releaseDate + "    " + updater.releaseSize
                    multiline: true
                }
                Label {
                    text: qsTr("此次更新包含修复和改进，建议所有用户升级")
                    multiline: true
                }
                Label {
                    text: updater.releaseNotes
                    textFormat: TextFormat.Plain
                    multiline: true
                }
            }
        }
    }

    attachedObjects: [
        FilePicker {
            id: packagePicker
            objectName: "barFilePicker"
            title: qsTr("选择 BAR 安装包")
            mode: FilePickerMode.Picker
            type: FileType.Other
            filter: ["*.bar", "*.BAR"]
            onFileSelected: {
                if (selectedFiles.length > 0)
                    page.updater.validateLocalPackage(selectedFiles[0])
            }
        },
        ComponentDefinition {
            id: settingsPage
            Page {
                objectName: "updateSettingsPage"
                property bool retainOnPop: true
                Container {
                    Header {
                        title: qsTr("更新设置")
                    }
                    Container {
                        leftPadding: ui.du(2)
                        topPadding: ui.du(2)
                        rightPadding: ui.du(2)
                        bottomPadding: ui.du(2)

                        CheckBox {
                            objectName: "startupCheck"
                            text: qsTr("启动时检查更新")
                            checked: page.updater.checkOnStartup
                            onCheckedChanged: page.updater.checkOnStartup = checked
                        }
                        DropDown {
                            objectName: "updateInterval"
                            title: qsTr("定期检查频率")
                            property variant days: [7, 1, 3, 0]
                            property bool ready: false
                            onCreationCompleted: {
                                selectedIndex = days.indexOf(page.updater.intervalDays)
                                ready = true
                            }
                            onSelectedIndexChanged: {
                                if (ready && selectedIndex >= 0)
                                    page.updater.intervalDays = days[selectedIndex]
                            }

                            options: [
                                Option { text: qsTr("每周") },
                                Option { text: qsTr("每天") },
                                Option { text: qsTr("每三天") },
                                Option { text: qsTr("关闭定期检查") }
                            ]
                        }
                    }
                }
            }
        },
        ComponentDefinition {
            id: historyPage
            Page {
                objectName: "updateHistoryPage"
                property bool retainOnPop: true
                titleBar: TitleBar {
                    title: qsTr("更新记录")
                    scrollBehavior: TitleBarScrollBehavior.NonSticky
                }
                ListView {
                    objectName: "updateHistoryList"
                    dataModel: page.updater.historyModel
                    listItemComponents: [
                        ListItemComponent {
                            type: "header"
                            Header {
                                title: ListItemData
                                navigation.focusPolicy: NavigationFocusPolicy.NotFocusable
                            }
                        },
                        ListItemComponent {
                            type: "item"
                            StandardListItem {
                                title: ListItemData.version
                                description: ListItemData.summary
                            }
                        }
                    ]
                    onTriggered: {
                        if (dataModel.itemType(indexPath) === "item") {
                            var entry = dataModel.data(indexPath)
                            page.detailsView = page.navigator.pushPage(historyDetails, function (details) {
                                details.loadEntry(entry)
                            }, page.detailsView)
                        }
                    }
                }
            }
        },
        ComponentDefinition {
            id: historyDetails
            Page {
                id: details
                objectName: "updateDetailsPage"
                property bool retainOnPop: true
                property string version
                property string releaseDate

                function loadEntry(entry) {
                    version = entry.version
                    releaseDate = entry.date
                    detailsModel.clear()
                    detailsModel.append(entry.blocks)
                    detailsList.scrollToPosition(ScrollPosition.Beginning, ScrollAnimation.None)
                }

                titleBar: TitleBar {
                    kind: TitleBarKind.FreeForm
                    kindProperties: FreeFormTitleBarKindProperties {
                        Container {
                            layout: DockLayout {}
                            leftPadding: ui.du(2)
                            rightPadding: ui.du(2)

                            Container {
                                verticalAlignment: VerticalAlignment.Center
                                Label {
                                    text: details.version
                                    textStyle.base: SystemDefaults.TextStyles.TitleText
                                    topMargin: 0
                                    bottomMargin: 0
                                }
                                Label {
                                    text: details.releaseDate
                                    visible: text.length > 0
                                    textStyle.base: SystemDefaults.TextStyles.SmallText
                                    topMargin: 0
                                    bottomMargin: 0
                                }
                            }
                        }
                    }
                }
                ListView {
                    id: detailsList
                    objectName: "updateDetailsList"
                    property real contentWidth: ui.du(45)
                    dataModel: ArrayDataModel {
                        id: detailsModel
                    }

                    function itemType(data, indexPath) {
                        return data.kind === "image" ? "image" : "text"
                    }

                    attachedObjects: LayoutUpdateHandler {
                        onLayoutFrameChanged: detailsList.contentWidth = layoutFrame.width
                    }

                    listItemComponents: [
                        ListItemComponent {
                            type: "text"
                            Container {
                                leftPadding: ui.du(2)
                                topPadding: ui.du(1)
                                rightPadding: ui.du(2)
                                bottomPadding: ui.du(1)
                                Label {
                                    text: ListItemData.text
                                    textFormat: TextFormat.Plain
                                    textStyle.fontSize: ListItemData.kind === "summary" ? FontSize.Large : FontSize.Default
                                    multiline: true
                                }
                            }
                        },
                        ListItemComponent {
                            type: "image"
                            Container {
                                id: pictureRow
                                property real usableWidth: ListItem.view.contentWidth - ui.du(4)
                                leftPadding: ui.du(2)
                                topPadding: ui.du(1)
                                rightPadding: ui.du(2)
                                bottomPadding: ui.du(1)
                                ImageView {
                                    imageSource: ListItemData.source
                                    accessibility.name: ListItemData.alt
                                    horizontalAlignment: HorizontalAlignment.Fill
                                    scalingMethod: ScalingMethod.AspectFit
                                    preferredHeight: Math.min(ui.du(100), Math.max(ui.du(12),
                                                     pictureRow.usableWidth * ListItemData.height / ListItemData.width))
                                }
                            }
                        }
                    ]
                }
            }
        }
    ]
}
