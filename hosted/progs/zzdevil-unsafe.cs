using System;

// Compiler options: /unsafe
// Devil: fixed buffers, pointers, stackalloc, sizeof on generic struct.
unsafe struct Vec { public int x; public short y; public byte z; }
unsafe class P {
    static void Main() {
        byte* q = stackalloc byte[4];
        q[0] = 1; q[3] = 4;
        Console.WriteLine(q[0] + q[3]);
        byte* r = q + 1; *r = 7;
        Console.WriteLine(q[1]);
        Console.WriteLine(sizeof(Vec));
        int x = 7; int* p = &x; *p = 9;
        Console.WriteLine(x);
        int* a = stackalloc int[3];
        a[0] = 10; a[1] = 20; a[2] = 30;
        Console.WriteLine(a[0] + a[1] + a[2]);
        Vec v; v.x = 1; v.y = 2; v.z = 3;
        Console.WriteLine(v.x + v.y + v.z);
        Console.WriteLine(sizeof(int));
        Console.WriteLine(sizeof(long));
    }
}
