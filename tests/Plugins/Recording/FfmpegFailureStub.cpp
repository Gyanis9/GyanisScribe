// 测试替身：模拟一份以非零码失败、并在首行写出真正错因的 ffmpeg 编码步骤。
// 只为验证日志保留完整输出、界面只拿短摘要，不解析参数也不做任何真实编码。
#include <cstdio>

int main()
{
    std::fputs("ERROR:  Unrecognized command: this is a deliberately long failing encoder output\n", stderr);
    for (int line = 0; line < 32; ++line)
    {
        std::fputs("usage filler line: -hide_banner -loglevel error -framerate 15 palettegen paletteuse\n", stderr);
    }
    std::fputs("Conversion failed: stub encoder always fails\n", stderr);
    return 3;
}
