using System;

struct P { public int a; public int b; }
class C
{
    static int Add(int x, int y) { return x + y; }
    public int Inst(int x) { return x * 2; }
    static void Main()
    {
        long t = 0;
        C c = new C();
        for (int i = 0; i < 300000; i++)
        {
            t += Add(i, 1);
            t += c.Inst(i);
        }
        Console.WriteLine(t);
    }
}
