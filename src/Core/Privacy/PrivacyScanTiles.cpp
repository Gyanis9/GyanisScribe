#include "Core/Privacy/PrivacyScanTiles.h"

#include <algorithm>
#include <utility>

namespace GyanisScribe::Core::Privacy
{
    namespace
    {
        /**
         * @brief 同一条物理行在相邻带里出现第二次时并进已有那一条，否则追加
         * @param lines 已并进来的行，坐标是全局的；就地修改
         * @param shifted 待并入的行，坐标已平移成全局
         * @details 判据是「文本相同且框相交」：只看文本会吞掉页面上真实重复的号码，
         *          只看位置又会吞掉上下紧邻的短行，两样一起看。
         *          被带边切过的部分行也不丢——比重叠区还高的行两带都不完整，
         *          丢掉就会两带一起丢，逃过隐私扫描；并框补齐后仍按这一判据去重。
         */
        void mergeOrAppendLine(QVector<OcrLine> &lines, OcrLine shifted)
        {
            const QString text = shifted.text();
            for (OcrLine &existing: lines)
            {
                if (existing.text() != text || !existing.boundingBox.intersects(shifted.boundingBox))
                {
                    continue;
                }
                existing.boundingBox = existing.boundingBox.united(shifted.boundingBox);
                for (const OcrWord &word: shifted.words)
                {
                    // 同一个词在两带各出现一次：框并起来而不是再记一遍，否则行文本会被词素重复拼两遍
                    auto same = std::find_if(existing.words.begin(), existing.words.end(), [&word](const OcrWord &kept)
                                             { return kept.text == word.text && kept.boundingBox.intersects(word.boundingBox); });
                    if (same != existing.words.end())
                    {
                        same->boundingBox = same->boundingBox.united(word.boundingBox);
                    } else
                    {
                        existing.words.push_back(word);
                    }
                }
                return;
            }
            lines.push_back(std::move(shifted));
        }
    } // namespace

    std::vector<QRect> scanTilesForImage(const QSize imageSize, const int bandHeight, const int overlap)
    {
        if (imageSize.width() <= 0 || imageSize.height() <= 0 || bandHeight <= 0 || overlap < 0 || overlap >= bandHeight)
        {
            return {};
        }

        std::vector<QRect> tiles;
        const int          step = bandHeight - overlap;
        for (int top = 0; top < imageSize.height(); top += step)
        {
            const int height = std::min(bandHeight, imageSize.height() - top);
            tiles.push_back(QRect{0, top, imageSize.width(), height});
            // 这一带已经够到图底就停：再走一步只会多切一个几乎重复的短带
            if (top + height >= imageSize.height())
            {
                break;
            }
        }
        return tiles;
    }

    OcrResult mergeTileResult(const OcrResult &merged, const OcrResult &tileResult, const QPoint tileOrigin, const int bandHeight, const bool isFirstBand, const bool isLastBand)
    {
        Q_UNUSED(bandHeight);
        Q_UNUSED(isFirstBand);
        Q_UNUSED(isLastBand);
        OcrResult result = merged;
        if (result.language.isEmpty())
        {
            result.language = tileResult.language;
        }

        for (const OcrLine &line: tileResult.lines)
        {
            OcrLine shifted;
            shifted.boundingBox = line.boundingBox.translated(tileOrigin);
            shifted.words.reserve(line.words.size());
            for (const OcrWord &word: line.words)
            {
                shifted.words.push_back(OcrWord{word.text, word.boundingBox.translated(tileOrigin)});
            }

            mergeOrAppendLine(result.lines, std::move(shifted));
        }
        return result;
    }
} // namespace GyanisScribe::Core::Privacy
