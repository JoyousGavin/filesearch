#include "filesearch/FileAnalyzer.hpp"

#include <algorithm>
#include <functional>
#include <numeric>
#include <queue>
#include <unordered_map>
#include <utility>

namespace filesearch::analysis {

namespace {

// reference_wrapper 可以隐式转换为 const FileInfo&，所以 FileOrdering 的比较函数能直接用于它，
// 堆和 nth_element 操作的是引用而不是整份 FileInfo（不复制路径字符串）
/**
 * @brief C++ 的容器不能直接保存引用
 * std::vector<const FileInfo&> 是非法的，因为要求 T 为对象类型，但引用不是对象
 * 使用 std::vector<FileInfo> 又会产生不必要的拷贝
 * 但 std::reference_wrapper<const FileInfo> 完美的提供了这一种机制
 */
using FileReference = std::reference_wrapper<const FileInfo>;
using FileComparator = bool (*)(const FileInfo&, const FileInfo&);

struct ExtensionTotals {
    std::size_t file_count = 0;
    std::uintmax_t total_bytes = 0;
};

}  // namespace

std::string_view ToString(TopAlgorithm top_algorithm) {
    switch (top_algorithm) {
        case TopAlgorithm::Heap:
            return "heap (priority_queue)";
        case TopAlgorithm::PartialSortCopy:
            return "partial_sort_copy";
        case TopAlgorithm::NthElement:
            return "nth_element + sort";
        case TopAlgorithm::FullSort:
            return "full sort";
    }
    return "unknown";
}

std::vector<ExtensionStatistics> FileAnalyzer::ComputeExtensionStatistics(std::span<const FileInfo> files) {
    std::unordered_map<std::string, ExtensionTotals> totals_by_extension;   // 通过不同后缀区分
    totals_by_extension.reserve(256);  // 预留桶，避免统计过程中反复 rehash
    for (const FileInfo& file : files) {
        ExtensionTotals& totals = totals_by_extension[file.extension];  // 不存在时 operator[] 会值初始化一个新条目
        ++totals.file_count;
        totals.total_bytes += file.size;
    }

    std::vector<ExtensionStatistics> statistics;
    statistics.reserve(totals_by_extension.size());
    for (auto& [extension, totals] : totals_by_extension) {
        statistics.push_back(ExtensionStatistics{extension, totals.file_count, totals.total_bytes});
    }
    std::sort(statistics.begin(), statistics.end(), [](const ExtensionStatistics& left, const ExtensionStatistics& right) {
        if (left.total_bytes != right.total_bytes) {
            return left.total_bytes > right.total_bytes;
        }
        return left.extension < right.extension;
    });  //call 上面的 lambda（按总大小降序，同大小按后缀名升序）
    return statistics;
}

std::uintmax_t FileAnalyzer::SumBytes(std::span<const FileInfo> files) {
    return std::accumulate(files.begin(), files.end(), std::uintmax_t{0},
                           [](std::uintmax_t running_total, const FileInfo& file) {
                               return running_total + file.size;
                           });  //call 上面的 lambda（std::accumulate 逐个累加）
}

std::vector<FileInfo> FileAnalyzer::TopLargest(std::span<const FileInfo> files, std::size_t top_count,
                                               TopAlgorithm top_algorithm) {
    switch (top_algorithm) {
        case TopAlgorithm::Heap:
            return TopLargestWithHeap(files, top_count);
        case TopAlgorithm::PartialSortCopy:
            return TopLargestWithPartialSortCopy(files, top_count);
        case TopAlgorithm::NthElement:
            return TopLargestWithNthElement(files, top_count);
        case TopAlgorithm::FullSort:
            return TopLargestWithFullSort(files, top_count);
    }
    return {};
}

std::vector<FileInfo> FileAnalyzer::TopLargestWithHeap(std::span<const FileInfo> files, std::size_t top_count) {
    if (top_count == 0) {
        return {};
    }
    // priority_queue 把比较器意义下“最大”的元素放在堆顶。比较器取“大小降序”时，
    // 排在最后的（最小的）文件被视为最大 -> 堆顶始终是当前 K 个里最小的那个，即小顶堆
    /**
     * @brief 小根堆 堆顶保存文件大小最小的元素
     * std::priority_queue 是根据比较器 FileComparator 来决定谁在前 
     * 而 BySizeDescending 是按照大小降序排列 大文件在前 小文件在后
     * 因此在 minimum_heap 中是按照 大 -> 小 的顺序排列的
     * 但是！top 得到的是 priority_queue 中最后面的那个元素
     * 因此 top 得到的是文件最小的那一个
     * @brief 默认情况下 std::priority_queue 是大根堆
     */
    std::priority_queue<FileReference, std::vector<FileReference>, FileComparator> minimum_heap(
        &FileOrdering::BySizeDescending);  //call filesearch::FileOrdering::BySizeDescending（push/pop 调整堆时调用）

    for (const FileInfo& file : files) {
        if (minimum_heap.size() < top_count) {
            minimum_heap.push(std::cref(file));
        } else if (FileOrdering::BySizeDescending(file, minimum_heap.top())) {
            // 新文件比堆里最小的还大：踢掉堆顶，换它进来
            minimum_heap.pop();
            minimum_heap.push(std::cref(file));
        }
    }

    std::vector<FileInfo> top_files;
    top_files.reserve(minimum_heap.size());
    while (!minimum_heap.empty()) {
        top_files.push_back(minimum_heap.top().get());
        minimum_heap.pop();
    }
    std::reverse(top_files.begin(), top_files.end());  // 小顶堆依次弹出的是从小到大，反转成从大到小
    return top_files;
}

std::vector<FileInfo> FileAnalyzer::TopLargestWithPartialSortCopy(std::span<const FileInfo> files,
                                                                  std::size_t top_count) {
    std::vector<FileInfo> top_files(std::min(top_count, files.size()));
    std::partial_sort_copy(files.begin(), files.end(), top_files.begin(), top_files.end(),
                           &FileOrdering::BySizeDescending);  //call filesearch::FileOrdering::BySizeDescending
    return top_files;
}

std::vector<FileInfo> FileAnalyzer::TopLargestWithNthElement(std::span<const FileInfo> files, std::size_t top_count) {
    std::vector<FileReference> references(files.begin(), files.end());
    const auto boundary = references.begin() + static_cast<std::ptrdiff_t>(std::min(top_count, references.size()));
    // nth_element 之后，boundary 之前的元素都不“小于” boundary 处的元素（但彼此无序），再只对这一段排序
    /**
     * @brief std::nth_element(first, nth, last, comp);
     * 执行完之后，nth 位置上的元素，相当于整个范围按 comp 排好序后该位置应该有的元素。
     * 比较器按照文件大小降序排列 因此 nth 位置前的文件大 nth 位置后的文件小
     * 之后再 sort 前半部分 按照降序排列
     */
    std::nth_element(references.begin(), boundary, references.end(),
                     &FileOrdering::BySizeDescending);  //call filesearch::FileOrdering::BySizeDescending
    std::sort(references.begin(), boundary, &FileOrdering::BySizeDescending);  //call filesearch::FileOrdering::BySizeDescending
    return std::vector<FileInfo>(references.begin(), boundary);
}

std::vector<FileInfo> FileAnalyzer::TopLargestWithFullSort(std::span<const FileInfo> files, std::size_t top_count) {
    std::vector<FileInfo> sorted_files(files.begin(), files.end());
    std::sort(sorted_files.begin(), sorted_files.end(), &FileOrdering::BySizeDescending);  //call filesearch::FileOrdering::BySizeDescending
    sorted_files.resize(std::min(top_count, sorted_files.size()));
    return sorted_files;
}

}  // namespace filesearch::analysis
