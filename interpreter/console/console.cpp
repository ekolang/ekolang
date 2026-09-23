#include "console.hpp"
#include <iostream>
#include <cstdlib>
#include <cctype>
#include <cmath>

void Console::print(double value) {
    if (value == std::floor(value)) {
        std::cout << static_cast<int>(value);
    } else {
        std::cout << value;
    }
}

void Console::println(double value) {
    print(value);
    std::cout << std::endl;
}

double Console::input(const std::string& prompt) {
    if (!prompt.empty()) {
        std::cout << prompt;
    }
    double val;
    std::cin >> val;
    return val;
}

void Console::clear() {
#ifdef _WIN32
    std::system("cls");
#else
    std::system("clear");
#endif
}

void Console::prompt(const std::string& message) {
    if (!message.empty()) {
        std::cout << message;
    }
}

std::string Console::read() {
    std::string line;
    std::getline(std::cin, line);
    return line;
}

std::string Console::read(const std::string& prompt) {
    if (!prompt.empty()) std::cout << prompt;
    return read();
}

void Console::write(const std::string& text) {
    std::cout << text;
}

void Console::write(const std::string& text, bool newline) {
    std::cout << text;
    if (newline) std::cout << std::endl;
}

bool Console::isWhite(char c) {
    return c == ' ' || c == '\t' || c == '\n' || c == '\r';
}

int Console::precedence(char op) {
    if (op == '+' || op == '-') return 1;
    if (op == '*' || op == '/') return 2;
    return 0;
}

double Console::applyOp(double a, double b, char op) {
    switch (op) {
        case '+': return a + b;
        case '-': return a - b;
        case '*': return a * b;
        case '/': return b != 0 ? a / b : 0;
        default: return 0;
    }
}

double Console::evalExpr(const std::string& src, size_t& pos) {
    std::stack<double> nums;
    std::stack<char> ops;
    size_t len = src.length();

    while (pos < len) {
        while (pos < len && isWhite(src[pos])) pos++;
        if (pos >= len) break;

        char c = src[pos];

        if (std::isdigit(c) || (c == '.' && pos + 1 < len && std::isdigit(src[pos + 1]))) {
            std::string numStr;
            while (pos < len && (std::isdigit(src[pos]) || src[pos] == '.')) {
                numStr += src[pos++];
            }
            nums.push(std::stod(numStr));
        }
        else if (c == '(') {
            pos++;
            nums.push(evalExpr(src, pos));
        }
        else if (c == ')') {
            pos++;
            break;
        }
        else if (c == '+' || c == '-' || c == '*' || c == '/') {
            while (!ops.empty() && precedence(ops.top()) >= precedence(c)) {
                double b = nums.top(); nums.pop();
                double a = nums.top(); nums.pop();
                char op = ops.top(); ops.pop();
                nums.push(applyOp(a, b, op));
            }
            ops.push(c);
            pos++;
        }
        else if (c == ',' || c == ';') {
            break;
        }
        else {
            pos++;
        }
    }

    while (!ops.empty()) {
        double b = nums.top(); nums.pop();
        double a = nums.top(); nums.pop();
        char op = ops.top(); ops.pop();
        nums.push(applyOp(a, b, op));
    }

    return nums.empty() ? 0 : nums.top();
}
