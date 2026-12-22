#pragma once

/**
 * @file DetachedTabs.h
 * @brief The Originating GV's record of its Detached GVs and of the tabs that left it.
 *
 * A tab is recorded from the moment it leaves the originating viewer until it is
 * attached back, closed or withdrawn. The record holds its place: while it exists,
 * no commit recreates the tab on the originating viewer. A tab that is moving
 * between viewers has a record without a host.
 *
 * It is internal and only keeps the books: it never calls a viewer. Calling a host
 * can add or remove records, so take a copy of what you iterate over.
 */

#include "engine/source/SourceTabs.h"

#include <QHash>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QVector>

#include <optional>
#include <string>
#include <utility>

class GraphicsViewer;

namespace graphics::source
{

/** What a tab shows: one resource, as one kind, of one source. */
struct TabAnchor
{
    GraphicsSourceBinding binding;
    DataTabAnchorKind kind = DataTabAnchorKind::Image;
    std::string resourceId;

    [[nodiscard]] friend bool operator==(const TabAnchor& left, const TabAnchor& right)
    {
        return left.binding == right.binding && left.kind == right.kind && left.resourceId == right.resourceId;
    }
};

class DetachedTabs final
{
public:
    using Host = QPointer<GraphicsViewer>;

    struct Tab
    {
        QString id;
        TabAnchor anchor;
        /** Viewer that shows the tab, or null while it is moving. */
        Host host;
    };

    /** Detached GVs in registration order. */
    [[nodiscard]] const QVector<Host>& hosts() const noexcept { return m_hosts; }
    /** Registers a Detached GV once. */
    void addHost(GraphicsViewer* host);
    /** Forgets a Detached GV and the tabs it shows; tabs that are moving stay recorded. */
    void removeHost(const GraphicsViewer* host);
    /** Forgets everything and returns the former hosts. */
    [[nodiscard]] QVector<Host> takeHosts();
    /** True without a host and without a recorded tab. */
    [[nodiscard]] bool isEmpty() const noexcept { return m_hosts.isEmpty() && m_tabs.isEmpty(); }

    /** Records a tab, replacing its earlier record. A null host marks it as moving. */
    void record(const QString& tabId, TabAnchor anchor, GraphicsViewer* host);
    void remove(const QString& tabId) { m_tabs.remove(tabId); }
    void removeSource(const GraphicsSourceBinding& binding);
    void removeAllTabs() { m_tabs.clear(); }

    [[nodiscard]] bool hasTabs() const noexcept { return !m_tabs.isEmpty(); }
    [[nodiscard]] bool contains(const QString& tabId) const { return m_tabs.contains(tabId); }
    /** True when the tab is recorded for exactly this anchor, so a stale handle never matches a newer record. */
    [[nodiscard]] bool isRecordedFor(const QString& tabId, const TabAnchor& anchor) const;
    /** Viewer that shows the tab; null when it is unknown or moving. */
    [[nodiscard]] GraphicsViewer* hostOf(const QString& tabId) const;
    /** Source of a recorded tab. */
    [[nodiscard]] std::optional<GraphicsSourceBinding> sourceOf(const QString& tabId) const;
    [[nodiscard]] bool hasTabsOf(const GraphicsSourceBinding& binding) const;
    /** Recorded tabs of one source, moving ones included. */
    [[nodiscard]] QVector<Tab> tabsOf(const GraphicsSourceBinding& binding) const;
    /** Viewers that show a tab of the source, each once. */
    [[nodiscard]] QVector<Host> hostsOf(const GraphicsSourceBinding& binding) const;
    /** Tabs that a viewer shows, moving ones excluded. */
    [[nodiscard]] QVector<Tab> hostedTabs() const;

private:
    struct Record
    {
        TabAnchor anchor;
        Host host;
    };

    QVector<Host> m_hosts;
    QHash<QString, Record> m_tabs;
};

} // namespace graphics::source
