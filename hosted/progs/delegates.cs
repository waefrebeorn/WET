using System;
class Program {
    static int Add(int a, int b) { return a + b; }
    static int Mul(int a, int b) { return a * b; }
    static void Main() {
        Func<int, int, int> f = Add;
        Console.WriteLine(f(2, 3).ToString());
        f = Mul;
        Console.WriteLine(f(2, 3).ToString());
        int cap = 10;
        Func<int, int> g = delegate(int x) { return x + cap; };
        Console.WriteLine(g(5).ToString());
    }
}
