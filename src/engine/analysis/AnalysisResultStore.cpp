#include "AnalysisResultStore.h"

#include <utility>

AnalysisResultPtr AnalysisResultStore::append(AnalysisResult result)
{
    if (result.resultId.isNull())
    {
        result.resultId = QUuid::createUuid();
    }

    auto published = std::make_shared<const AnalysisResult>(std::move(result));
    m_results.push_back(published);
    return published;
}

bool AnalysisResultStore::remove(const QUuid& resultId)
{
    for (auto it = m_results.begin(); it != m_results.end(); ++it)
    {
        if (*it != nullptr && (*it)->resultId == resultId)
        {
            m_results.erase(it);
            return true;
        }
    }
    return false;
}

int AnalysisResultStore::removeRegion(const AnalysisRegionKey& regionKey)
{
    int removed = 0;
    for (auto it = m_results.begin(); it != m_results.end();)
    {
        if (*it != nullptr && (*it)->region.key() == regionKey)
        {
            it = m_results.erase(it);
            ++removed;
        }
        else
        {
            ++it;
        }
    }
    return removed;
}

void AnalysisResultStore::clear()
{
    m_results.clear();
}

QVector<AnalysisResultPtr> AnalysisResultStore::results() const
{
    return m_results;
}

bool AnalysisResultStore::contains(const QUuid& resultId) const
{
    for (const AnalysisResultPtr& result : m_results)
    {
        if (result != nullptr && result->resultId == resultId)
        {
            return true;
        }
    }
    return false;
}

int AnalysisResultStore::size() const noexcept
{
    return m_results.size();
}
