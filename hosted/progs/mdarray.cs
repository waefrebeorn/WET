using System;

/* Row-major access into a rank-2 array, by the element type and by `Get(i,j)`, plus the shape
 * questions a program asks about it. */
class MD
{
    static void Main()
    {
        int[,] a = { { 0, 1 }, { 2, 3 }, { 4, 5 } };      /* 3 rows x 2 columns */
        Console.WriteLine(a[1, 1]);
        Console.WriteLine(a[2, 0]);
        Console.WriteLine(a.Length);
        Console.WriteLine(a.GetLength(0) + "x" + a.GetLength(1));
        Console.WriteLine(a.Rank);

        short[,] s = new short[4, 2];
        s[1, 1] = 3;
        s[3, 0] = 9;
        Console.WriteLine(s[1, 1]);
        Console.WriteLine(s[3, 0]);
        Console.WriteLine(s.Length);

        long[,,] m = new long[2, 3, 2];
        m[1, 2, 1] = 11;
        Console.WriteLine(m[1, 2, 1]);
        Console.WriteLine(m.Length);

        /* the SAME shape, filled by RuntimeHelpers.InitializeArray instead of by Set */
        short[,] j = new short[4, 2] { { 0, 1 }, { 2, 3 }, { 4, 5 }, { 6, 7 } };
        Console.WriteLine(j[0, 0] + "," + j[0, 1] + "," + j[1, 0] + "," + j[1, 1]);
        Console.WriteLine(j[3, 1]);

        /* an initializer blob whose element is 8 bytes wide */
        long[,] q = new long[2, 2] { { 5, 6 }, { 7, 8 } };
        Console.WriteLine(q[1, 0] + "," + q[1, 1]);

        char[,] c = new char[2, 2] { { 'w', 'u' }, { 'b', 'u' } };
        Console.WriteLine("" + c[0, 0] + c[0, 1] + c[1, 0] + c[1, 1]);

        /* an initializer whose elements are computed at run time: csc emits newobj + Set(i, j),
         * not an RVA blob */
        int foo = 1;
        int[,] boo = new int[,] { { foo, foo + 10 }, { foo + 3, foo + 10 } };
        Console.WriteLine(boo[0, 0] + "," + boo[0, 1] + "," + boo[1, 0] + "," + boo[1, 1]);

        long[,,] m3 = new long[2, 3, 2] { { { 0, 1 }, { 2, 3 }, { 4, 5 } }, { { 6, 7 }, { 8, 9 }, { 10, 11 } } };
        Console.WriteLine(m3[1, 1, 1]);
        Console.WriteLine(m3[0, 2, 1]);
    }
}
