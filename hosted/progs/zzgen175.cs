using System;
class X {
    static unsafe void Main() {
        char[] array = new char[10];
        array[5] = 'j';
        fixed (char* pa = array) {
            char* pb = pa + 1;
            long d = pb - pa;
            Console.WriteLine("d=" + d);
            Console.WriteLine("lit=" + (pb - pa));
            Console.WriteLine("eq=" + ((pb - pa) == 1));
            int[] ia = new int[4];
            fixed (int* qa = ia) {
                int* qb = qa + 2;
                Console.WriteLine("di=" + (qb - qa));
            }
        }
    }
}
