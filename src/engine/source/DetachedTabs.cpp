#include "engine/source/DetachedTabs.h"

#include "engine/GraphicsViewer.h"

#include <algorithm>

namespace graphics::source
{

void DetachedTabs::addHost(GraphicsViewer* const host)
{
    if (!m_hosts.contains(host)) m_hosts.push_back(host);
}

void DetachedTabs::removeHost(const GraphicsViewer* const host)
{
    m_hosts.removeIf([host](const Host& candidate) { return candidate.isNull() || candidate.data() == host; });
    m_tabs.removeIf([host](const auto& tab) { return host != nullptr && tab.value().host.data() == host; });
}

QVector<DetachedTabs::Host> DetachedTabs::takeHosts()
{
    m_tabs.clear();
    return std::exchange(m_hosts, {});
}

void DetachedTabs::record(const QString& tabId, TabAnchor anchor, GraphicsViewer* const host)
{
    m_tabs.insert(tabId, Record{std::move(anchor), host});
}

void DetachedTabs::removeSource(const GraphicsSourceBinding& binding)
{
    m_tabs.removeIf([&binding](const auto& tab) { return tab.value().anchor.binding == binding; });
}

bool DetachedTabs::isRecordedFor(const QString& tabId, const TabAnchor& anchor) const
{
    const auto found = m_tabs.constFind(tabId);
    return found != m_tabs.cend() && found->anchor == anchor;
}

GraphicsViewer* DetachedTabs::hostOf(const QString& tabId) const
{
    const auto found = m_tabs.constFind(tabId);
    return found == m_tabs.cend() ? nullptr : found->host.data();
}

std::optional<GraphicsSourceBinding> DetachedTabs::sourceOf(const QString& tabId) const
{
    const auto found = m_tabs.constFind(tabId);
    return found == m_tabs.cend() ? std::nullopt : std::make_optional(found->anchor.binding);
}

bool DetachedTabs::hasTabsOf(const GraphicsSourceBinding& binding) const
{
    return std::any_of(m_tabs.cbegin(), m_tabs.cend(),
                       [&binding](const Record& tab) { return tab.anchor.binding == binding; });
}

QVector<DetachedTabs::Tab> DetachedTabs::tabsOf(const GraphicsSourceBinding& binding) const
{
    QVector<Tab> tabs;
    for (const auto& [id, tab] : m_tabs.asKeyValueRange())
    {
        if (tab.anchor.binding == binding) tabs.push_back({id, tab.anchor, tab.host});
    }
    return tabs;
}

QVector<DetachedTabs::Host> DetachedTabs::hostsOf(const GraphicsSourceBinding& binding) const
{
    QVector<Host> hosts;
    for (const Record& tab : m_tabs)
    {
        if (tab.anchor.binding == binding && tab.host != nullptr && !hosts.contains(tab.host)) hosts.push_back(tab.host);
    }
    return hosts;
}

QVector<DetachedTabs::Tab> DetachedTabs::hostedTabs() const
{
    QVector<Tab> tabs;
    for (const auto& [id, tab] : m_tabs.asKeyValueRange())
    {
        if (tab.host != nullptr) tabs.push_back({id, tab.anchor, tab.host});
    }
    return tabs;
}

} // namespace graphics::source
