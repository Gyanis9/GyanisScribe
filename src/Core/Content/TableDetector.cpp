#include "Core/Content/TableDetector.h"

#include <QStringList>

#include <algorithm>
#include <cmath>
#include <numeric>
#include <optional>
#include <span>
#include <utility>

namespace GyanisScribe::Core
{
    namespace
    {
        /// 首行高度超过行高中位数的这个倍数且横跨不足列数时，按多级表头处理
        inline constexpr double kMultiLevelHeaderHeightFactor = 1.3;

        /// 参与检测的一行：只保留有效词，bounds 由词框并集得到
        struct TableRow
        {
            int              firstLineIndex = -1;
            int              lastLineIndex  = -1;
            QVector<OcrWord> words;
            QRect            bounds;
        };

        /// 行内一处留白：gapLeft/gapRight 是左右单元格的边界，position 是留白中点
        struct BoundaryCandidate
        {
            double position = 0.0;
            int    gapLeft  = 0;
            int    gapRight = 0;
            int    rowIndex = 0;
        };

        /// 多行留白聚类后的一处列分界
        struct BoundaryCluster
        {
            double       positionSum    = 0.0;
            int          candidateCount = 0;
            int          gapLeft        = 0;
            int          gapRight       = 0;
            QVector<int> rows;

            [[nodiscard]] double position() const
            {
                return candidateCount > 0 ? positionSum / candidateCount : 0.0;
            }
        };

        /// 通过列分界与列数校验的一张候选表
        struct TableCandidate
        {
            bool                      complex = false;
            int                       rows    = 0;
            int                       columns = 0;
            QVector<QVector<QString>> cells;
            QRect                     boundingBox;
            int                       firstLine  = 0;
            int                       lastLine   = -1;
            double                    confidence = 0.0;
            QString                   complexReason;
        };

        /// 从整份结果算出的版面基准值
        struct BodyMetrics
        {
            double medianLineHeight = 1.0;
            double medianWordHeight = 1.0;
            double medianRowPitch   = 1.0; ///< 相邻行顶边的间距中位数：格内文字高之外还有单元格内边距与边框
        };

        [[nodiscard]] bool isUsableWord(const OcrWord &word)
        {
            return !word.text.trimmed().isEmpty() && word.boundingBox.width() > 0 && word.boundingBox.height() > 0;
        }

        [[nodiscard]] int horizontalRight(const QRect &rect)
        {
            // QRect::right() 是闭区间坐标（left + width - 1），算留白时要用开区间边界
            return rect.left() + rect.width();
        }

        [[nodiscard]] int verticalBottom(const QRect &rect)
        {
            return rect.top() + rect.height();
        }

        [[nodiscard]] QRect unionOfWords(const QVector<OcrWord> &words)
        {
            QRect bounds;
            for (const OcrWord &word: words)
            {
                bounds = bounds.isNull() ? word.boundingBox : bounds.united(word.boundingBox);
            }
            return bounds;
        }

        int medianOf(QVector<int> &values)
        {
            if (values.isEmpty())
            {
                return 0;
            }
            std::sort(values.begin(), values.end());
            const qsizetype middle = values.size() / 2;
            if (values.size() % 2 != 0)
            {
                return values.at(middle);
            }
            return (values.at(middle - 1) + values.at(middle)) / 2;
        }

        /// 同一视觉行上的多格会被 OCR 拆成多条纵带重叠的行：先并成一条逻辑行，
        /// 检测器才看得到行内的多格；first/last 记住被并的源行下标范围
        struct SourceLine
        {
            OcrLine line;
            int     firstIndex = 0;
            int     lastIndex  = 0;
        };

        [[nodiscard]] QVector<SourceLine> mergeSameBandLines(const QVector<OcrLine> &lines)
        {
            QVector<qsizetype> order;
            order.reserve(lines.size());
            for (qsizetype index = 0; index < lines.size(); ++index)
            {
                if (!lines.at(index).words.isEmpty())
                {
                    order.push_back(index);
                }
            }
            // 按顶边从上到下扫描，只与仍可能纵向重叠的活动行带比较；原先每行都比对全部已合并行，
            // 长文档（尤其按列输出、每格一行）时是 O(L²)。同一视觉行上的格子纵带必然重叠，
            // 上下相邻行之间留着行距，不会并到一起。
            std::stable_sort(order.begin(), order.end(),
                             [&lines](const qsizetype left, const qsizetype right)
                             {
                                 const int leftTop  = lines.at(left).boundingBox.top();
                                 const int rightTop = lines.at(right).boundingBox.top();
                                 return leftTop != rightTop ? leftTop < rightTop : left < right;
                             });
            QVector<SourceLine> merged;
            QVector<qsizetype>  active;
            for (const qsizetype index: order)
            {
                const OcrLine &line       = lines.at(index);
                const int      lineTop    = line.boundingBox.top();
                const int      lineBottom = line.boundingBox.bottom();
                qsizetype      joined     = -1;
                for (qsizetype activeIndex = 0; activeIndex < active.size();)
                {
                    const qsizetype targetIndex = active.at(activeIndex);
                    const SourceLine &target    = merged.at(targetIndex);
                    if (target.line.boundingBox.bottom() <= lineTop)
                    {
                        // 后续行的顶边不会变小，这个行带不会再与任何行的纵带重叠
                        active.removeAt(activeIndex);
                        continue;
                    }
                    if (lineTop < target.line.boundingBox.bottom() && target.line.boundingBox.top() < lineBottom
                        && (joined < 0 || target.firstIndex < merged.at(joined).firstIndex))
                    {
                        // 与原逐行扫描一致：多个重叠行带时并进最早创建（源下标最小）的那个
                        joined = targetIndex;
                    }
                    ++activeIndex;
                }
                if (joined >= 0)
                {
                    SourceLine &target = merged[joined];
                    target.line.words += line.words;
                    target.line.boundingBox = target.line.boundingBox.united(line.boundingBox);
                    target.firstIndex       = std::min(target.firstIndex, static_cast<int>(index));
                    target.lastIndex        = std::max(target.lastIndex, static_cast<int>(index));
                    continue;
                }
                merged.push_back(SourceLine{line, static_cast<int>(index), static_cast<int>(index)});
                active.push_back(merged.size() - 1);
            }
            // 保持与原逐行扫描相同的首次出现顺序，交回调用方时结果顺序不变。
            std::sort(merged.begin(), merged.end(),
                      [](const SourceLine &left, const SourceLine &right)
                      {
                          return left.firstIndex < right.firstIndex;
                      });
            return merged;
        }

        /// 过滤空行与空词，按阅读顺序返回行，并顺带算出行高基准值
        [[nodiscard]] QVector<TableRow> collectRows(const QVector<SourceLine> &lines, BodyMetrics &metrics)
        {
            QVector<TableRow> rows;
            QVector<int>      lineHeights;
            QVector<int>      wordHeights;

            for (const SourceLine &source: lines)
            {
                const OcrLine &line = source.line;

                QVector<OcrWord> words;
                words.reserve(line.words.size());
                for (const OcrWord &word: line.words)
                {
                    if (!isUsableWord(word))
                    {
                        continue;
                    }
                    OcrWord cleaned = word;
                    cleaned.text    = word.text.trimmed();
                    words.push_back(std::move(cleaned));
                }
                if (words.isEmpty())
                {
                    continue;
                }

                std::sort(words.begin(), words.end(),
                          [](const OcrWord &left, const OcrWord &right)
                          {
                              if (left.boundingBox.left() != right.boundingBox.left())
                              {
                                  return left.boundingBox.left() < right.boundingBox.left();
                              }
                              return left.boundingBox.top() < right.boundingBox.top();
                          });

                TableRow row;
                row.firstLineIndex = source.firstIndex;
                row.lastLineIndex  = source.lastIndex;
                row.words          = std::move(words);
                row.bounds         = unionOfWords(row.words);
                lineHeights.push_back(row.bounds.height());
                for (const OcrWord &word: row.words)
                {
                    wordHeights.push_back(word.boundingBox.height());
                }
                rows.push_back(std::move(row));
            }

            // 识别结果通常已按阅读顺序给出，这里仍按坐标排序，避免个别引擎行序抖动
            std::stable_sort(rows.begin(), rows.end(),
                             [](const TableRow &left, const TableRow &right)
                             {
                                 if (left.bounds.top() != right.bounds.top())
                                 {
                                     return left.bounds.top() < right.bounds.top();
                                 }
                                 return left.bounds.left() < right.bounds.left();
                             });

            // 中位数可能因退化输入为 0，统一抬到 1，后续阈值与除法不至于失效
            // 相邻行顶边的间距：表格里它还包含单元格内边距与边框，光按文字高分段会把行切散
            QVector<int> rowPitches;
            for (qsizetype index = 1; index < rows.size(); ++index)
            {
                rowPitches.push_back(rows.at(index).bounds.top() - rows.at(index - 1).bounds.top());
            }

            metrics.medianLineHeight = static_cast<double>(std::max(1, medianOf(lineHeights)));
            metrics.medianWordHeight = static_cast<double>(std::max(1, medianOf(wordHeights)));
            metrics.medianRowPitch   = static_cast<double>(std::max(1, medianOf(rowPitches)));
            return rows;
        }

        [[nodiscard]] bool rangesOverlapHorizontally(const QRect &left, const QRect &right)
        {
            return left.left() < horizontalRight(right) && right.left() < horizontalRight(left);
        }

        [[nodiscard]] bool isSameTableBlock(const TableRow &previous, const TableRow &current, const double verticalLimit)
        {
            const int verticalGap = current.bounds.top() - verticalBottom(previous.bounds);
            return static_cast<double>(verticalGap) <= verticalLimit && rangesOverlapHorizontally(previous.bounds, current.bounds);
        }

        /// 一段相邻行在 rows 里的下标区间；不复制行本身
        struct RowSegment
        {
            qsizetype first = 0;
            qsizetype count = 0;
        };

        /// 按纵向间距与横向重叠把相邻行并成候选行段
        [[nodiscard]] QVector<RowSegment> collectSegments(const QVector<TableRow> &rows, const double verticalLimit)
        {
            QVector<RowSegment> segments;
            qsizetype           segmentStart = 0;
            for (qsizetype index = 1; index < rows.size(); ++index)
            {
                if (isSameTableBlock(rows.at(index - 1), rows.at(index), verticalLimit))
                {
                    continue;
                }
                segments.push_back(RowSegment{segmentStart, index - segmentStart});
                segmentStart = index;
            }
            if (segmentStart < rows.size())
            {
                segments.push_back(RowSegment{segmentStart, rows.size() - segmentStart});
            }
            return segments;
        }

        /// 收集每行单元格之间的留白；单格行不产生分界，但保留在行段里参与复杂表判定
        [[nodiscard]] QVector<BoundaryCandidate> collectBoundaryCandidates(const std::span<const TableRow> rows, const double cellGap)
        {
            QVector<BoundaryCandidate> candidates;
            for (qsizetype rowIndex = 0; rowIndex < static_cast<qsizetype>(rows.size()); ++rowIndex)
            {
                const QVector<OcrWord> &words = rows[rowIndex].words;
                if (words.size() < 2)
                {
                    continue;
                }

                int cellRight = horizontalRight(words.first().boundingBox);
                for (qsizetype wordIndex = 1; wordIndex < words.size(); ++wordIndex)
                {
                    const QRect &wordBounds = words.at(wordIndex).boundingBox;
                    const int    gap        = wordBounds.left() - cellRight;
                    if (static_cast<double>(gap) < cellGap)
                    {
                        // 词间留白不足一个单元格间隙，仍属于同一格
                        cellRight = std::max(cellRight, horizontalRight(wordBounds));
                        continue;
                    }

                    const double position = (static_cast<double>(cellRight) + static_cast<double>(wordBounds.left())) / 2.0;
                    candidates.push_back(BoundaryCandidate{position, cellRight, wordBounds.left(), static_cast<int>(rowIndex)});
                    cellRight = horizontalRight(wordBounds);
                }
            }
            return candidates;
        }

        /// 把各行的留白中点聚成列分界，聚类结果记录有多少行支持它
        /// @note 中点距离不超过容差，或两行的留白区间重叠，都视为同一处列分界。
        ///       一行里缺掉中间单元格时留下的长留白会同时覆盖相邻两处真实分界：先按重叠并簇，
        ///       再在簇内按 position 排序找最大的相邻间隔；间隔超过 chainTolerance 且两侧各有
        ///       至少两个候选时拆成两簇。这样长留白两侧都有真实分界证据时会拆开，
        ///       而同一列第一行短文本、第二行长文本时每侧只有一个候选，仍保持合并。
        [[nodiscard]] QVector<BoundaryCluster> clusterBoundaries(const QVector<BoundaryCandidate> &candidates, const double tolerance, const double chainTolerance)
        {
            const qsizetype count = candidates.size();
            QVector<int>    parents(count, 0);
            std::iota(parents.begin(), parents.end(), 0);

            const auto findRoot = [&parents](int index)
            {
                while (parents.at(index) != index)
                {
                    parents[index] = parents.at(parents.at(index));
                    index          = parents.at(index);
                }
                return index;
            };

            const auto unite = [&parents, &findRoot](const int left, const int right)
            {
                const int leftRoot  = findRoot(left);
                const int rightRoot = findRoot(right);
                if (leftRoot != rightRoot)
                {
                    parents[rightRoot] = leftRoot;
                }
            };

            // 同类关系是「中点距离不超过容差」或「两处留白区间重叠」。两种关系各自都是区间图：
            // 都按一个端点排序后只并相邻的连通链就得到与全对比较相同的连通分量，O(C log C)。
            QVector<int> byPosition(static_cast<qsizetype>(count));
            std::iota(byPosition.begin(), byPosition.end(), 0);
            std::sort(byPosition.begin(), byPosition.end(),
                      [&candidates](const int left, const int right)
                      {
                          if (candidates.at(left).position != candidates.at(right).position)
                          {
                              return candidates.at(left).position < candidates.at(right).position;
                          }
                          return left < right;
                      });
            for (qsizetype index = 1; index < byPosition.size(); ++index)
            {
                const int previous = byPosition.at(index - 1);
                const int current  = byPosition.at(index);
                if (candidates.at(current).position - candidates.at(previous).position <= tolerance)
                {
                    unite(previous, current);
                }
            }

            // 两行的留白区间重叠时，中点会因左右单元格宽度不同而错开，仍属同一处列分界；
            // 缺格留下的长留白跨过两处真实分界，由后面的簇内拆分处理，这里不再限中点距离。
            // 按 gapLeft 扫描并记住右端最远的候选：能与它重叠的区间都与当前连通块相连。
            QVector<int> byGapLeft = byPosition;
            std::sort(byGapLeft.begin(), byGapLeft.end(),
                      [&candidates](const int left, const int right)
                      {
                          if (candidates.at(left).gapLeft != candidates.at(right).gapLeft)
                          {
                              return candidates.at(left).gapLeft < candidates.at(right).gapLeft;
                          }
                          if (candidates.at(left).gapRight != candidates.at(right).gapRight)
                          {
                              return candidates.at(left).gapRight > candidates.at(right).gapRight;
                          }
                          return left < right;
                      });
            int farthest = -1;
            for (const int index: byGapLeft)
            {
                const BoundaryCandidate &current = candidates.at(index);
                if (farthest >= 0 && current.gapLeft <= candidates.at(farthest).gapRight)
                {
                    unite(farthest, index);
                }
                if (farthest < 0 || current.gapRight > candidates.at(farthest).gapRight)
                {
                    farthest = index;
                }
            }

            QVector<QVector<int>> membersByRoot(count);
            for (qsizetype index = 0; index < count; ++index)
            {
                membersByRoot[findRoot(static_cast<int>(index))].push_back(static_cast<int>(index));
            }

            const auto aggregate = [&candidates](const QVector<int> &indices)
            {
                BoundaryCluster cluster;
                for (const int index: indices)
                {
                    const BoundaryCandidate &candidate = candidates.at(index);
                    if (cluster.candidateCount == 0)
                    {
                        cluster.gapLeft  = candidate.gapLeft;
                        cluster.gapRight = candidate.gapRight;
                    } else
                    {
                        cluster.gapLeft  = std::min(cluster.gapLeft, candidate.gapLeft);
                        cluster.gapRight = std::max(cluster.gapRight, candidate.gapRight);
                    }
                    cluster.positionSum += candidate.position;
                    ++cluster.candidateCount;
                    cluster.rows.push_back(candidate.rowIndex);
                }
                // 同一行可能贡献多处留白；排序去重后 rows 的支持行数不变，省掉逐个线性查重
                std::sort(cluster.rows.begin(), cluster.rows.end());
                cluster.rows.erase(std::unique(cluster.rows.begin(), cluster.rows.end()), cluster.rows.end());
                return cluster;
            };

            QVector<BoundaryCluster> clusters;
            for (QVector<int> &indices: membersByRoot)
            {
                if (indices.isEmpty())
                {
                    continue;
                }
                std::sort(indices.begin(), indices.end(),
                          [&candidates](const int left, const int right) { return candidates.at(left).position < candidates.at(right).position; });

                double    largestGap = 0.0;
                qsizetype splitAt    = -1;
                for (qsizetype index = 1; index < indices.size(); ++index)
                {
                    const double gap = candidates.at(indices.at(index)).position - candidates.at(indices.at(index - 1)).position;
                    if (gap > largestGap)
                    {
                        largestGap = gap;
                        splitAt    = index;
                    }
                }

                // 只有两侧都攒够两个候选才拆：短/长文本在同一列边界上各只留一个候选，不能被拆散
                const bool canSplit = largestGap > chainTolerance && splitAt >= 2 && indices.size() - splitAt >= 2;
                if (canSplit)
                {
                    clusters.push_back(aggregate(indices.mid(0, splitAt)));
                    clusters.push_back(aggregate(indices.mid(splitAt)));
                } else
                {
                    clusters.push_back(aggregate(indices));
                }
            }
            return clusters;
        }

        /// 按选定的列分界把词落格，并判定复杂条件与置信度
        [[nodiscard]] std::optional<TableCandidate> buildCandidate(const std::span<const TableRow> rows, const BodyMetrics &metrics)
        {
            // 段内至少要有两行各含至少两个词，否则只是少量文字碰巧对齐，不足以构成表格
            int multiWordRowCount = 0;
            for (const TableRow &row: rows)
            {
                if (row.words.size() >= 2)
                {
                    ++multiWordRowCount;
                }
            }
            if (multiWordRowCount < kMinTableRows)
            {
                return std::nullopt;
            }

            const double cellGap   = std::max(2.0, kTableCellGapFactor * metrics.medianWordHeight);
            const double tolerance = kTableBoundaryTolerance * metrics.medianWordHeight;

            const QVector<BoundaryCandidate> candidates = collectBoundaryCandidates(rows, cellGap);
            if (candidates.isEmpty())
            {
                return std::nullopt;
            }

            // 长留白跨过相邻两处真实分界时，中点会落在两者中间；超过这个距离就各自成簇，别串成一列
            const QVector<BoundaryCluster> clusters = clusterBoundaries(candidates, tolerance, kTableBoundaryChainFactor * metrics.medianWordHeight);

            // 支持率的分母是段内总行数；单格表头或合并单元格的行没有分界，但仍计入分母
            const int requiredSupport = std::max(1, static_cast<int>(std::ceil(kTableBoundarySupport * static_cast<double>(rows.size()))));

            QVector<BoundaryCluster> supported;
            for (const BoundaryCluster &cluster: clusters)
            {
                if (static_cast<int>(cluster.rows.size()) >= requiredSupport)
                {
                    supported.push_back(cluster);
                }
            }
            if (supported.isEmpty())
            {
                return std::nullopt;
            }
            std::sort(supported.begin(), supported.end(), [](const BoundaryCluster &left, const BoundaryCluster &right) { return left.position() < right.position(); });

            const int columns = static_cast<int>(supported.size()) + 1;
            if (columns < kMinTableColumns || columns > kMaxTableColumns)
            {
                return std::nullopt;
            }

            QVector<double> separators;
            separators.reserve(supported.size());
            for (const BoundaryCluster &cluster: supported)
            {
                separators.push_back(cluster.position());
            }

            const qsizetype           rowCount = rows.size();
            QVector<QVector<QString>> cells(rowCount, QVector<QString>(columns));
            QVector<int>              nonEmptyCounts(rowCount, 0);
            QVector<QVector<int>>     cellTextWidths(rowCount, QVector<int>(columns, 0));
            for (qsizetype rowIndex = 0; rowIndex < rowCount; ++rowIndex)
            {
                QVector<QVector<OcrWord>> wordsByColumn(columns);
                for (const OcrWord &word: rows[rowIndex].words)
                {
                    const double center    = static_cast<double>(word.boundingBox.center().x());
                    const auto   separator = std::upper_bound(separators.cbegin(), separators.cend(), center);
                    int          column    = static_cast<int>(separator - separators.cbegin());
                    column                 = std::clamp(column, 0, columns - 1);
                    wordsByColumn[column].push_back(word);
                }

                for (int column = 0; column < columns; ++column)
                {
                    QVector<OcrWord> &cellWords = wordsByColumn[column];
                    if (cellWords.isEmpty())
                    {
                        continue;
                    }
                    std::sort(cellWords.begin(), cellWords.end(), [](const OcrWord &left, const OcrWord &right) { return left.boundingBox.left() < right.boundingBox.left(); });
                    // 这一格文字宽取词框并集宽度：从最左词的左边到最右词的右边
                    cellTextWidths[rowIndex][column] = horizontalRight(cellWords.back().boundingBox) - cellWords.front().boundingBox.left();
                    QStringList parts;
                    parts.reserve(cellWords.size());
                    for (const OcrWord &word: cellWords)
                    {
                        parts.append(word.text);
                    }
                    cells[rowIndex][column] = parts.join(QLatin1Char(' '));
                    ++nonEmptyCounts[rowIndex];
                }
            }

            QStringList reasons;
            if (columns == 2)
            {
                // 两栏正文与两列表格的几何可以一模一样：正常行距下每一行左右两段都是长句，
                // 词框几乎顶满各自列宽。列宽由列分界与整段文字外接框推出，逐行看两格是否都铺满；
                // 绝大多数行都铺满时，这是正文而不是可按列还原的表格
                QRect tableBounds;
                for (const TableRow &row: rows)
                {
                    tableBounds = tableBounds.isNull() ? row.bounds : tableBounds.united(row.bounds);
                }
                const int split      = static_cast<int>(std::lround(separators.front()));
                const int leftWidth  = split - tableBounds.left();
                const int rightWidth = horizontalRight(tableBounds) - split;
                if (leftWidth > 0 && rightWidth > 0)
                {
                    int filledRows = 0;
                    for (qsizetype rowIndex = 0; rowIndex < rowCount; ++rowIndex)
                    {
                        const double leftFill  = static_cast<double>(cellTextWidths.at(rowIndex).at(0)) / static_cast<double>(leftWidth);
                        const double rightFill = static_cast<double>(cellTextWidths.at(rowIndex).at(1)) / static_cast<double>(rightWidth);
                        if (leftFill > kTableTwoColumnProseFillFactor && rightFill > kTableTwoColumnProseFillFactor)
                        {
                            ++filledRows;
                        }
                    }
                    // 表格行的内边距会把行距抬到行高的两倍以上；正常行距的正文没有这段留白。
                    // 少了这条，带内边距的两列长文本表（真实表格常见）会被误判成正文
                    const bool compactLines = metrics.medianRowPitch <= kTableTwoColumnProsePitchFactor * metrics.medianLineHeight;
                    if (compactLines && static_cast<double>(filledRows) / static_cast<double>(rowCount) >= kTableTwoColumnProseRowFraction)
                    {
                        reasons.append(QStringLiteral("两栏文字均接近列宽，疑似两栏正文"));
                    }
                }
            }

            bool        crossesColumnBoundary = false;
            for (const TableRow &row: rows)
            {
                for (const OcrWord &word: row.words)
                {
                    const double wordLeft  = static_cast<double>(word.boundingBox.left());
                    const double wordRight = static_cast<double>(horizontalRight(word.boundingBox));
                    for (const double separator: separators)
                    {
                        if (wordLeft < separator - tolerance && wordRight > separator + tolerance)
                        {
                            crossesColumnBoundary = true;
                            break;
                        }
                    }
                    if (crossesColumnBoundary)
                    {
                        break;
                    }
                }
                if (crossesColumnBoundary)
                {
                    break;
                }
            }
            if (crossesColumnBoundary)
            {
                reasons.append(QStringLiteral("表格中有文字跨过列边界"));
            }

            bool hasMiddleEmptyCell = false;
            for (qsizetype rowIndex = 0; rowIndex < rowCount && !hasMiddleEmptyCell; ++rowIndex)
            {
                qsizetype firstNonEmpty = -1;
                qsizetype lastNonEmpty  = -1;
                for (int column = 0; column < columns; ++column)
                {
                    if (cells.at(rowIndex).at(column).isEmpty())
                    {
                        continue;
                    }
                    if (firstNonEmpty < 0)
                    {
                        firstNonEmpty = column;
                    }
                    lastNonEmpty = column;
                }
                for (qsizetype column = firstNonEmpty + 1; column < lastNonEmpty; ++column)
                {
                    if (cells.at(rowIndex).at(column).isEmpty())
                    {
                        hasMiddleEmptyCell = true;
                        break;
                    }
                }
            }
            if (hasMiddleEmptyCell)
            {
                reasons.append(QStringLiteral("某行中间列缺少文字"));
            }

            bool hasInconsistentCounts = false;
            for (const int count: nonEmptyCounts)
            {
                if (count != nonEmptyCounts.first())
                {
                    hasInconsistentCounts = true;
                    break;
                }
            }
            if (hasInconsistentCounts)
            {
                reasons.append(QStringLiteral("各行非空单元格数不一致"));
            }

            // 首行又高又少格，通常是横跨多列的多级表头
            const double firstRowHeight = static_cast<double>(rows.front().bounds.height());
            if (nonEmptyCounts.first() < columns && firstRowHeight > kMultiLevelHeaderHeightFactor * metrics.medianLineHeight)
            {
                reasons.append(QStringLiteral("首行高度异常，疑似多级表头"));
            }

            bool hasBoundaryMismatch = false;
            for (const BoundaryCandidate &candidate: candidates)
            {
                bool matchesColumn = false;
                for (const double separator: separators)
                {
                    const bool isNear      = std::abs(candidate.position - separator) <= tolerance;
                    const bool isContained = candidate.gapLeft <= separator && candidate.gapRight >= separator;
                    if (isNear || isContained)
                    {
                        matchesColumn = true;
                        break;
                    }
                }
                if (!matchesColumn)
                {
                    hasBoundaryMismatch = true;
                    break;
                }
            }
            if (hasBoundaryMismatch)
            {
                reasons.append(QStringLiteral("行内单元格边界与表格列不一致"));
            }

            int completeRows = 0;
            for (const int count: nonEmptyCounts)
            {
                if (count == columns)
                {
                    ++completeRows;
                }
            }
            const double confidence = static_cast<double>(completeRows) / static_cast<double>(rowCount);

            bool complex = !reasons.isEmpty();
            // 不复杂但完整度不够时同样不能导出 CSV，归入复杂表说明原因
            if (!complex && confidence < kTableSimpleConfidence)
            {
                complex = true;
                reasons.append(QStringLiteral("表格结构不完整，无法按列还原"));
            }

            TableCandidate candidate;
            candidate.complex       = complex;
            candidate.rows          = static_cast<int>(rowCount);
            candidate.columns       = columns;
            candidate.cells         = std::move(cells);
            candidate.firstLine     = rows.front().firstLineIndex;
            candidate.lastLine      = rows.front().lastLineIndex;
            candidate.confidence    = confidence;
            candidate.complexReason = reasons.join(QStringLiteral("；"));
            for (const TableRow &row: rows)
            {
                // 行段按坐标排序，原结果里的行下标可能倒序；首末行取下标的最小值与最大值
                candidate.firstLine   = std::min(candidate.firstLine, row.firstLineIndex);
                candidate.lastLine    = std::max(candidate.lastLine, row.lastLineIndex);
                candidate.boundingBox = candidate.boundingBox.isNull() ? row.bounds : candidate.boundingBox.united(row.bounds);
            }
            return candidate;
        }

        [[nodiscard]] TableDetection toDetection(TableCandidate candidate)
        {
            TableDetection detection;
            detection.found         = true;
            detection.complex       = candidate.complex;
            detection.rows          = candidate.rows;
            detection.columns       = candidate.columns;
            detection.cells         = std::move(candidate.cells);
            detection.boundingBox   = candidate.boundingBox;
            detection.firstLine     = candidate.firstLine;
            detection.lastLine      = candidate.lastLine;
            detection.confidence    = candidate.confidence;
            detection.complexReason = std::move(candidate.complexReason);
            return detection;
        }
    } // namespace

    TableDetection detectTable(const OcrResult &result)
    {
        BodyMetrics               metrics;
        const QVector<SourceLine> lines = mergeSameBandLines(result.lines);
        const QVector<TableRow>   rows  = collectRows(lines, metrics);
        if (rows.size() < kMinTableRows)
        {
            return {};
        }

        // 行距比文字高大一截是表格的常态（单元格内边距 + 边框）；只看行高会把每行切成独立段。
        // 上限取两者中较大的那一个，两个独立表格之间的大段留白仍会断开
        const double                     verticalLimit = std::max(kTableVerticalGapFactor * metrics.medianLineHeight, kTableRowPitchGapFactor * metrics.medianRowPitch);
        const QVector<RowSegment>        segments      = collectSegments(rows, verticalLimit);

        std::optional<TableCandidate> bestSimple;
        std::optional<TableCandidate> bestComplex;
        for (const RowSegment &segment: segments)
        {
            if (segment.count < kMinTableRows)
            {
                continue;
            }
            const std::span<const TableRow> segmentRows{rows.constData() + segment.first, static_cast<size_t>(segment.count)};
            std::optional<TableCandidate>   candidate = buildCandidate(segmentRows, metrics);
            if (!candidate)
            {
                continue;
            }

            const int area = candidate->rows * candidate->columns;
            if (!candidate->complex && candidate->confidence >= kTableSimpleConfidence)
            {
                // 多个简单表并存时取面积最大的那张；同面积保留先出现的
                if (!bestSimple || area > bestSimple->rows * bestSimple->columns)
                {
                    bestSimple = std::move(candidate);
                }
                continue;
            }
            // 没有简单表时，复杂表只用来向界面说明「检测到复杂表格」
            if (!bestComplex || area > bestComplex->rows * bestComplex->columns)
            {
                bestComplex = std::move(candidate);
            }
        }

        if (bestSimple)
        {
            return toDetection(std::move(*bestSimple));
        }
        if (bestComplex)
        {
            return toDetection(std::move(*bestComplex));
        }
        return {};
    }
} // namespace GyanisScribe::Core
