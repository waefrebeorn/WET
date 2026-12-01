using System;

class Program
{
    // Pointers are the one part of IL this runtime cannot dodge: a managed pointer is a real
    // address here, and `ldind`/`stind` on it are what a by-ref already uses.
    static unsafe void Main()
    {
        int x = 41;
        int* p = &x;
        *p = *p + 1;
        Console.WriteLine(x);
        Console.WriteLine(*p);
        Console.WriteLine(sizeof(int));
        Console.WriteLine(sizeof(double));
        Console.WriteLine(sizeof(byte));

        int[] arr = { 10, 20, 30, 40 };
        fixed (int* q = arr)
        {
            Console.WriteLine(q[2]);
            *(q + 3) = 44;
        }
        Console.WriteLine(arr[3]);

        int* stack = stackalloc int[4];
        for (int i = 0; i < 4; i++) stack[i] = i * i;
        Console.WriteLine(stack[3]);

        byte* raw = stackalloc byte[8];
        for (int i = 0; i < 8; i++) raw[i] = (byte)(i + 1);
        Console.WriteLine(raw[7]);

        long big = 0x0102030405060708L;
        byte* bp = (byte*)&big;
        Console.WriteLine(bp[0]);
        Console.WriteLine(bp[7]);

        int a = 5, b = 7;
        Swap(&a, &b);
        Console.WriteLine(a + "/" + b);

        Console.WriteLine(p == &x);
        Console.WriteLine((long)(p + 1) - (long)p);
    }

    static unsafe void Swap(int* a, int* b)
    {
        int t = *a;
        *a = *b;
        *b = t;
    }
}
