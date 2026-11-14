#pragma once

/**
 * @file GraphicsSampleBuffer.h
 * @brief Owning-or-borrowed contiguous sample buffer used by range, point-cloud,
 *        surface-mesh and scalar-field payloads.
 *
 * A buffer is either owning (a private `std::vector<T>`, the behavior this type
 * replaces) or borrowed (a typed pointer into storage retained by a
 * `std::shared_ptr<const void>` owner). A borrowed buffer is read-only through
 * const access; the first non-const mutation copies the samples into private
 * storage and releases the borrow, so copies of one borrowed buffer share the
 * owner until one of them is written.
 *
 * The encoded stream that produces borrowed buffers guarantees little-endian
 * host-order samples aligned to `alignof(T)`. Callers must reject a borrowed
 * span whose address violates that alignment instead of falling back to a copy.
 */

#include <algorithm>
#include <cstddef>
#include <initializer_list>
#include <iterator>
#include <memory>
#include <stdexcept>
#include <utility>
#include <vector>

template <typename T>
class GraphicsSampleBuffer final
{
public:
    using value_type = T;
    using size_type = std::size_t;
    using difference_type = std::ptrdiff_t;
    using reference = T&;
    using const_reference = const T&;
    using pointer = T*;
    using const_pointer = const T*;
    using iterator = T*;
    using const_iterator = const T*;
    using reverse_iterator = std::reverse_iterator<iterator>;
    using const_reverse_iterator = std::reverse_iterator<const_iterator>;

    GraphicsSampleBuffer() = default;
    GraphicsSampleBuffer(std::initializer_list<T> values) : m_owned(values) {}
    explicit GraphicsSampleBuffer(std::vector<T> values) : m_owned(std::move(values)) {}
    GraphicsSampleBuffer(const std::size_t count, const T& value) : m_owned(count, value) {}

    GraphicsSampleBuffer(const GraphicsSampleBuffer& other)
        : m_owned(other.m_owned)
        , m_owner(other.m_owner)
        , m_borrowedData(other.m_borrowedData)
        , m_borrowedSize(other.m_borrowedSize)
    {
    }

    GraphicsSampleBuffer(GraphicsSampleBuffer&& other) noexcept
        : m_owned(std::move(other.m_owned))
        , m_owner(std::move(other.m_owner))
        , m_borrowedData(other.m_borrowedData)
        , m_borrowedSize(other.m_borrowedSize)
    {
        other.m_borrowedData = nullptr;
        other.m_borrowedSize = 0;
    }

    GraphicsSampleBuffer& operator=(const GraphicsSampleBuffer& other)
    {
        if (this != std::addressof(other))
        {
            m_owned = other.m_owned;
            m_owner = other.m_owner;
            m_borrowedData = other.m_borrowedData;
            m_borrowedSize = other.m_borrowedSize;
            m_scratch.clear();
        }
        return *this;
    }

    GraphicsSampleBuffer& operator=(GraphicsSampleBuffer&& other) noexcept
    {
        if (this != std::addressof(other))
        {
            m_owned = std::move(other.m_owned);
            m_owner = std::move(other.m_owner);
            m_borrowedData = other.m_borrowedData;
            m_borrowedSize = other.m_borrowedSize;
            m_scratch.clear();
            other.m_borrowedData = nullptr;
            other.m_borrowedSize = 0;
        }
        return *this;
    }

    GraphicsSampleBuffer& operator=(std::initializer_list<T> values)
    {
        m_owned.assign(values.begin(), values.end());
        releaseBorrow();
        return *this;
    }

    GraphicsSampleBuffer& operator=(const std::vector<T>& values)
    {
        m_owned = values;
        releaseBorrow();
        return *this;
    }

    GraphicsSampleBuffer& operator=(std::vector<T>&& values)
    {
        m_owned = std::move(values);
        releaseBorrow();
        return *this;
    }

    /**
     * @brief Creates a read-only view over storage retained by @p owner.
     * @param owner Storage that keeps the samples alive; shared by copies.
     * @param data  First typed sample; may be null only when @p size is zero.
     * @param size  Sample count.
     */
    [[nodiscard]] static GraphicsSampleBuffer borrowed(
        std::shared_ptr<const void> owner, const T* data, const std::size_t size)
    {
        GraphicsSampleBuffer result;
        if (size != 0)
        {
            result.m_owner = std::move(owner);
            result.m_borrowedData = data;
            result.m_borrowedSize = size;
        }
        return result;
    }

    /** True while samples are shared with an encoded span instead of owned. */
    [[nodiscard]] bool isBorrowed() const noexcept { return m_borrowedSize != 0; }
    /** Owner of a borrowed span; empty for owning buffers. */
    [[nodiscard]] const std::shared_ptr<const void>& borrowedOwner() const noexcept { return m_owner; }

    [[nodiscard]] const T* data() const noexcept
    {
        return isBorrowed() ? m_borrowedData : m_owned.data();
    }

    /** Mutating access materializes a borrowed span before returning private storage. */
    T* data()
    {
        materialize();
        return m_owned.data();
    }

    [[nodiscard]] std::size_t size() const noexcept
    {
        return isBorrowed() ? m_borrowedSize : m_owned.size();
    }

    [[nodiscard]] bool empty() const noexcept { return size() == 0; }

    /**
     * @brief Declared storage capacity.
     * @return The owning vector capacity, or the borrowed sample count, which is
     *         the amount retained through the shared owner.
     */
    [[nodiscard]] std::size_t capacity() const noexcept
    {
        return isBorrowed() ? m_borrowedSize : m_owned.capacity();
    }

    [[nodiscard]] const T& operator[](const std::size_t index) const noexcept
    {
        return isBorrowed() ? m_borrowedData[index] : m_owned[index];
    }

    T& operator[](const std::size_t index)
    {
        materialize();
        return m_owned[index];
    }

    [[nodiscard]] const T& at(const std::size_t index) const
    {
        if (index >= size())
        {
            throw std::out_of_range("GraphicsSampleBuffer index out of range");
        }
        return (*this)[index];
    }

    T& at(const std::size_t index)
    {
        if (index >= size())
        {
            throw std::out_of_range("GraphicsSampleBuffer index out of range");
        }
        return (*this)[index];
    }

    [[nodiscard]] const T& front() const noexcept { return (*this)[0]; }
    T& front()
    {
        materialize();
        return m_owned.front();
    }

    [[nodiscard]] const T& back() const noexcept { return (*this)[size() - 1U]; }
    T& back()
    {
        materialize();
        return m_owned.back();
    }

    [[nodiscard]] const_iterator cbegin() const noexcept { return data(); }
    [[nodiscard]] const_iterator cend() const noexcept { return data() + size(); }
    [[nodiscard]] const_iterator begin() const noexcept { return cbegin(); }
    [[nodiscard]] const_iterator end() const noexcept { return cend(); }

    iterator begin() { return data(); }
    iterator end()
    {
        T* const samples = data();
        return samples + size();
    }

    [[nodiscard]] const_reverse_iterator crbegin() const noexcept { return const_reverse_iterator(cend()); }
    [[nodiscard]] const_reverse_iterator crend() const noexcept { return const_reverse_iterator(cbegin()); }
    [[nodiscard]] const_reverse_iterator rbegin() const noexcept { return crbegin(); }
    [[nodiscard]] const_reverse_iterator rend() const noexcept { return crend(); }
    reverse_iterator rbegin() { return reverse_iterator(end()); }
    reverse_iterator rend() { return reverse_iterator(begin()); }

    void clear() noexcept
    {
        if (isBorrowed())
        {
            releaseBorrow();
            m_owned.clear();
        }
        else
        {
            m_owned.clear();
        }
        m_scratch.clear();
    }

    void reserve(const std::size_t count)
    {
        materialize();
        m_owned.reserve(count);
    }

    void shrink_to_fit()
    {
        materialize();
        m_owned.shrink_to_fit();
    }

    void resize(const std::size_t count)
    {
        materialize();
        m_owned.resize(count);
    }

    void resize(const std::size_t count, const T& value)
    {
        materialize();
        m_owned.resize(count, value);
    }

    void push_back(const T& value)
    {
        materialize();
        m_owned.push_back(value);
    }

    void push_back(T&& value)
    {
        materialize();
        m_owned.push_back(std::move(value));
    }

    void pop_back()
    {
        materialize();
        m_owned.pop_back();
    }

    void assign(const std::size_t count, const T& value)
    {
        materialize();
        m_owned.assign(count, value);
    }

    template <typename InputIt>
    void assign(InputIt first, InputIt last)
    {
        materialize();
        m_owned.assign(first, last);
    }

    void assign(std::initializer_list<T> values)
    {
        materialize();
        m_owned.assign(values.begin(), values.end());
    }

    iterator insert(const_iterator position, const T& value)
    {
        const std::size_t index = static_cast<std::size_t>(position - cdata());
        materialize();
        m_owned.insert(m_owned.cbegin() + static_cast<difference_type>(index), value);
        return m_owned.data() + index;
    }

    iterator insert(const_iterator position, T&& value)
    {
        const std::size_t index = static_cast<std::size_t>(position - cdata());
        materialize();
        m_owned.insert(m_owned.cbegin() + static_cast<difference_type>(index), std::move(value));
        return m_owned.data() + index;
    }

    iterator insert(const_iterator position, std::initializer_list<T> values)
    {
        const std::size_t index = static_cast<std::size_t>(position - cdata());
        std::vector<T> copy(values);
        materialize();
        m_owned.insert(m_owned.cbegin() + static_cast<difference_type>(index), copy.cbegin(), copy.cend());
        return m_owned.data() + index;
    }

    template <typename InputIt>
    iterator insert(const_iterator position, InputIt first, InputIt last)
    {
        const std::size_t index = static_cast<std::size_t>(position - cdata());
        if (isBorrowed())
        {
            std::vector<T> copy(first, last);
            materialize();
            m_owned.insert(m_owned.cbegin() + static_cast<difference_type>(index), copy.cbegin(), copy.cend());
        return m_owned.data() + index;
        }
        m_owned.insert(m_owned.cbegin() + static_cast<difference_type>(index), first, last);
        return m_owned.data() + index;
    }

    iterator erase(const_iterator position)
    {
        const std::size_t index = static_cast<std::size_t>(position - cdata());
        materialize();
        return m_owned.erase(m_owned.cbegin() + static_cast<difference_type>(index));
    }

    iterator erase(const_iterator first, const_iterator last)
    {
        const std::size_t beginIndex = static_cast<std::size_t>(first - cdata());
        const std::size_t endIndex = static_cast<std::size_t>(last - cdata());
        materialize();
        return m_owned.erase(m_owned.cbegin() + static_cast<difference_type>(beginIndex),
                             m_owned.cbegin() + static_cast<difference_type>(endIndex));
    }

    void swap(GraphicsSampleBuffer& other) noexcept
    {
        m_owned.swap(other.m_owned);
        m_owner.swap(other.m_owner);
        std::swap(m_borrowedData, other.m_borrowedData);
        std::swap(m_borrowedSize, other.m_borrowedSize);
        m_scratch.clear();
        other.m_scratch.clear();
    }

    /** @brief Copies the logical samples into a plain vector. */
    [[nodiscard]] std::vector<T> toVector() const
    {
        return std::vector<T>(data(), data() + size());
    }

    /**
     * @brief Address compatibility for adapters that take `&field` as a vector pointer.
     * @note The returned pointer stays valid while this buffer is not mutated. Use
     *       std::addressof when the buffer identity itself is required.
     */
    std::vector<T>* operator&()
    {
        materialize();
        return &m_owned;
    }

    const std::vector<T>* operator&() const
    {
        if (!isBorrowed())
        {
            return &m_owned;
        }
        m_scratch.assign(m_borrowedData, m_borrowedData + m_borrowedSize);
        return &m_scratch;
    }

    /** @brief Compatibility view over private storage; materializes a borrow. */
    operator std::vector<T>&()
    {
        materialize();
        return m_owned;
    }

    /**
     * @brief Compatibility view used by existing vector-taking functions.
     * @note For a borrowed buffer this materializes a transient copy so the
     *       reference remains valid; prefer data()/size() on hot read paths.
     */
    operator const std::vector<T>&() const
    {
        if (!isBorrowed())
        {
            return m_owned;
        }
        m_scratch.assign(m_borrowedData, m_borrowedData + m_borrowedSize);
        return m_scratch;
    }

    friend bool operator==(const GraphicsSampleBuffer& left, const GraphicsSampleBuffer& right)
    {
        return left.size() == right.size() && std::equal(left.cbegin(), left.cend(), right.cbegin());
    }

    friend bool operator!=(const GraphicsSampleBuffer& left, const GraphicsSampleBuffer& right)
    {
        return !(left == right);
    }

    friend bool operator==(const GraphicsSampleBuffer& left, const std::vector<T>& right)
    {
        return left.size() == right.size() && std::equal(left.cbegin(), left.cend(), right.cbegin());
    }

    friend bool operator!=(const GraphicsSampleBuffer& left, const std::vector<T>& right)
    {
        return !(left == right);
    }

    friend bool operator==(const std::vector<T>& left, const GraphicsSampleBuffer& right)
    {
        return right == left;
    }

    friend bool operator!=(const std::vector<T>& left, const GraphicsSampleBuffer& right)
    {
        return !(right == left);
    }

private:
    [[nodiscard]] const T* cdata() const noexcept
    {
        return isBorrowed() ? m_borrowedData : m_owned.data();
    }

    void releaseBorrow() noexcept
    {
        m_owner.reset();
        m_borrowedData = nullptr;
        m_borrowedSize = 0;
    }

    void materialize()
    {
        if (!isBorrowed())
        {
            m_scratch.clear();
            return;
        }
        m_owned.assign(m_borrowedData, m_borrowedData + m_borrowedSize);
        releaseBorrow();
        m_scratch.clear();
    }

    std::vector<T> m_owned;
    std::shared_ptr<const void> m_owner;
    const T* m_borrowedData = nullptr;
    std::size_t m_borrowedSize = 0;
    mutable std::vector<T> m_scratch;
};
