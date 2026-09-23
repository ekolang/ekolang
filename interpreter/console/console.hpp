#ifndef CONSOLE_HPP
#define CONSOLE_HPP

#include <string>
#include <vector>
#include <stack>

class Console {
public:
    static void print(double value);
    static void println(double value);
    static double input(const std::string& prompt = "");
    static void clear();
    static void prompt(const std::string& message);

    // 10.4 标准 I/O 补全
    static std::string read();                       // 读取一行文本（无提示）
    static std::string read(const std::string& prompt); // 打印提示后读取一行
    static void write(const std::string& text);      // 输出文本（不换行）
    static void write(const std::string& text, bool newline); // 可控制是否换行

    static double evalExpr(const std::string& src, size_t& pos);

private:
    static int precedence(char op);
    static double applyOp(double a, double b, char op);
    static bool isWhite(char c);
};

#endif
