using Ryujinx.Graphics.Shader.Decoders;
using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using Ryujinx.Graphics.Shader.Translation;
using static Ryujinx.Graphics.Shader.IntermediateRepresentation.OperandHelper;

namespace Ryujinx.Graphics.Shader.Instructions
{
    // The upstream residual method depends on FP32 denormal and rounding behavior
    // that Vulkan need not provide. Keep the finite arithmetic in two u32 words
    // so directed instructions work without shaderInt64 or float-control features.
    static class InstEmitDirectedFp32
    {
        private const int FractionMask = 0x007fffff;
        private const int Infinity = 0x7f800000;
        private const int SignMask = int.MinValue;

        private readonly record struct Words(Operand High, Operand Low);
        private readonly record struct Term(Words Magnitude, Operand Exponent, Operand Sign);

        public static Operand Modify(EmitterContext ctx, Operand value, bool absolute, bool negate, bool ftz)
        {
            if (absolute)
            {
                value = ctx.BitwiseAnd(value, Const(int.MaxValue));
            }
            if (negate)
            {
                value = ctx.BitwiseExclusiveOr(value, Const(SignMask));
            }
            return Flush(ctx, value, ftz);
        }

        public static Operand Flush(EmitterContext ctx, Operand value, bool ftz)
        {
            if (!ftz)
            {
                return value;
            }
            Operand abs = ctx.BitwiseAnd(value, Const(int.MaxValue));
            return ctx.ConditionalSelect(ctx.ICompareLessUnsigned(abs, Const(0x00800000)), ctx.BitwiseAnd(value, Const(SignMask)), value);
        }

        public static Operand Add(EmitterContext ctx, RoundMode mode, Operand a, Operand b)
        {
            return Combine(ctx, mode, Decode(ctx, a), Decode(ctx, b), ctx.FPAdd(a, b), Finite(ctx, a, b));
        }

        public static Operand Multiply(EmitterContext ctx, RoundMode mode, Operand a, Operand b, int scale)
        {
            Term product = Product(ctx, a, b, scale);
            return Pack(ctx, mode, product.Magnitude, product.Exponent, product.Sign, ctx.FPMultiply(a, b), Finite(ctx, a, b));
        }

        public static Operand FusedMultiplyAdd(EmitterContext ctx, RoundMode mode, Operand a, Operand b, Operand c)
        {
            Operand finite = ctx.BitwiseAnd(Finite(ctx, a, b), IsFinite(ctx, c));
            return Combine(ctx, mode, Product(ctx, a, b, 0), Decode(ctx, c), ctx.FPFusedMultiplyAdd(a, b, c), finite);
        }

        private static Operand IsFinite(EmitterContext ctx, Operand bits)
        {
            return ctx.ICompareNotEqual(ctx.BitwiseAnd(bits, Const(Infinity)), Const(Infinity));
        }

        private static Operand Finite(EmitterContext ctx, Operand a, Operand b)
        {
            return ctx.BitwiseAnd(IsFinite(ctx, a), IsFinite(ctx, b));
        }

        // All values, including subnormals, use an exact integer significand.
        // Exponent here refers to its least significant bit.
        private static Term Decode(EmitterContext ctx, Operand bits)
        {
            Operand exponent = ctx.BitwiseAnd(ctx.ShiftRightU32(bits, Const(23)), Const(255));
            Operand implicitBit = ctx.ConditionalSelect(ctx.ICompareEqual(exponent, Const(0)), Const(0), Const(1 << 23));
            Operand fraction = ctx.BitwiseOr(ctx.BitwiseAnd(bits, Const(FractionMask)), implicitBit);
            Operand scale = ctx.ISubtract(ctx.IMaximumS32(exponent, Const(1)), Const(150));
            return new Term(new Words(Const(0), fraction), scale, ctx.BitwiseAnd(bits, Const(SignMask)));
        }

        private static Term Product(EmitterContext ctx, Operand a, Operand b, int scale)
        {
            Term left = Decode(ctx, a), right = Decode(ctx, b);
            Operand x = left.Magnitude.Low, y = right.Magnitude.Low;
            return new Term(new Words(ctx.MultiplyHighU32(x, y), ctx.IMultiply(x, y)),
                ctx.IAdd(ctx.IAdd(left.Exponent, right.Exponent), Const(scale)), ctx.BitwiseExclusiveOr(left.Sign, right.Sign));
        }

        private static Operand IsZero(EmitterContext ctx, Words value)
        {
            return ctx.ICompareEqual(ctx.BitwiseOr(value.High, value.Low), Const(0));
        }

        private static Operand HighestBit(EmitterContext ctx, Words value)
        {
            return ctx.ConditionalSelect(ctx.ICompareNotEqual(value.High, Const(0)),
                ctx.IAdd(ctx.FindMSBU32(value.High), Const(32)), ctx.FindMSBU32(value.Low));
        }

        private static Words ShiftLeft(EmitterContext ctx, Words value, Operand distance)
        {
            Operand count = ctx.BitwiseAnd(distance, Const(31));
            Operand inverse = ctx.BitwiseAnd(ctx.ISubtract(Const(0), count), Const(31));
            Operand cross = ctx.ConditionalSelect(ctx.ICompareEqual(count, Const(0)), Const(0), ctx.ShiftRightU32(value.Low, inverse));
            Operand low = ctx.ShiftLeft(value.Low, count);
            Operand high = ctx.BitwiseOr(ctx.ShiftLeft(value.High, count), cross);
            Operand wide = ctx.ICompareGreaterOrEqual(distance, Const(32));
            return new Words(ctx.ConditionalSelect(wide, low, high), ctx.ConditionalSelect(wide, Const(0), low));
        }

        // Preserve discarded bits as a sticky bit. A term has at most 48 bits;
        // a shift large enough to lose bits cannot cause close cancellation.
        private static Words ShiftRightSticky(EmitterContext ctx, Words value, Operand distance)
        {
            Operand count = ctx.BitwiseAnd(distance, Const(31));
            Operand inverse = ctx.BitwiseAnd(ctx.ISubtract(Const(0), count), Const(31));
            Operand mask = ctx.ISubtract(ctx.ShiftLeft(Const(1), count), Const(1));
            Operand cross = ctx.ConditionalSelect(ctx.ICompareEqual(count, Const(0)), Const(0), ctx.ShiftLeft(value.High, inverse));
            Operand high = ctx.ShiftRightU32(value.High, count);
            Operand low = ctx.BitwiseOr(ctx.ShiftRightU32(value.Low, count), cross);
            Operand discardedLow = ctx.BitwiseAnd(value.Low, mask);
            Operand discardedWide = ctx.BitwiseOr(value.Low, ctx.BitwiseAnd(value.High, mask));
            Operand wide = ctx.ICompareGreaterOrEqual(distance, Const(32));
            Operand pastEnd = ctx.ICompareGreaterOrEqual(distance, Const(64));
            Operand shifted = ctx.ConditionalSelect(pastEnd, Const(0), ctx.ConditionalSelect(wide, high, low));
            Operand dropped = ctx.ConditionalSelect(pastEnd, ctx.BitwiseOr(value.High, value.Low),
                ctx.ConditionalSelect(wide, discardedWide, discardedLow));
            return new Words(ctx.ConditionalSelect(wide, Const(0), high),
                ctx.BitwiseOr(shifted, ctx.ConditionalSelect(ctx.ICompareNotEqual(dropped, Const(0)), Const(1), Const(0))));
        }

        private static Term Normalize(EmitterContext ctx, Term term)
        {
            Operand msb = HighestBit(ctx, term.Magnitude);
            Operand exponent = ctx.ConditionalSelect(ctx.ICompareLess(msb, Const(0)), Const(-512), ctx.IAdd(term.Exponent, msb));
            return new Term(ShiftLeft(ctx, term.Magnitude, ctx.ISubtract(Const(62), ctx.IMaximumS32(msb, Const(0)))), exponent, term.Sign);
        }

        private static Operand Combine(EmitterContext ctx, RoundMode mode, Term a, Term b, Operand special, Operand finite)
        {
            a = Normalize(ctx, a);
            b = Normalize(ctx, b);
            Operand exponent = ctx.IMaximumS32(a.Exponent, b.Exponent);
            Words x = ShiftRightSticky(ctx, a.Magnitude, ctx.ISubtract(exponent, a.Exponent));
            Words y = ShiftRightSticky(ctx, b.Magnitude, ctx.ISubtract(exponent, b.Exponent));
            Operand sameSign = ctx.ICompareEqual(a.Sign, b.Sign);
            Operand xSmaller = ctx.BitwiseOr(ctx.ICompareLessUnsigned(x.High, y.High),
                ctx.BitwiseAnd(ctx.ICompareEqual(x.High, y.High), ctx.ICompareLessUnsigned(x.Low, y.Low)));
            Words larger = Select(ctx, xSmaller, y, x), smaller = Select(ctx, xSmaller, x, y);
            Operand differenceLow = ctx.ISubtract(larger.Low, smaller.Low);
            Operand borrow = ctx.ConditionalSelect(ctx.ICompareLessUnsigned(larger.Low, smaller.Low), Const(1), Const(0));
            Words difference = new(ctx.ISubtract(ctx.ISubtract(larger.High, smaller.High), borrow), differenceLow);
            Operand sumLow = ctx.IAdd(x.Low, y.Low);
            Operand carry = ctx.ConditionalSelect(ctx.ICompareLessUnsigned(sumLow, x.Low), Const(1), Const(0));
            Words sum = new(ctx.IAdd(ctx.IAdd(x.High, y.High), carry), sumLow);
            Words magnitude = Select(ctx, sameSign, sum, difference);
            Operand zeroSign = Const(mode == RoundMode.Rm ? SignMask : 0);
            Operand differenceSign = ctx.ConditionalSelect(IsZero(ctx, difference), zeroSign, ctx.ConditionalSelect(xSmaller, b.Sign, a.Sign));
            return Pack(ctx, mode, magnitude, ctx.ISubtract(exponent, Const(62)),
                ctx.ConditionalSelect(sameSign, a.Sign, differenceSign), special, finite);
        }

        private static Words Select(EmitterContext ctx, Operand condition, Words whenTrue, Words whenFalse)
        {
            return new Words(ctx.ConditionalSelect(condition, whenTrue.High, whenFalse.High),
                ctx.ConditionalSelect(condition, whenTrue.Low, whenFalse.Low));
        }

        private static Operand Pack(EmitterContext ctx, RoundMode mode, Words magnitude, Operand scale, Operand sign, Operand special, Operand finite)
        {
            Operand bit = HighestBit(ctx, magnitude);
            Operand exponent = ctx.IAdd(scale, bit);
            Words aligned = ShiftLeft(ctx, magnitude, ctx.ISubtract(Const(63), ctx.IMaximumS32(bit, Const(0))));
            // The top bit is 63, so all 24 FP32 significand bits are in the
            // high word. A subnormal shifts them farther to the right.
            Operand subnormalShift = ctx.IMaximumS32(ctx.ISubtract(Const(-126), exponent), Const(0));
            Operand shift = ctx.IAdd(subnormalShift, Const(8));
            Operand count = ctx.IMinimumS32(shift, Const(31));
            Operand tooSmall = ctx.ICompareGreaterOrEqual(shift, Const(32));
            Operand fraction = ctx.ConditionalSelect(tooSmall, Const(0), ctx.ShiftRightU32(aligned.High, count));
            Operand mask = ctx.ISubtract(ctx.ShiftLeft(Const(1), count), Const(1));
            Operand discarded = ctx.BitwiseOr(ctx.BitwiseAnd(aligned.High, mask), aligned.Low);
            Operand inexact = ctx.BitwiseOr(tooSmall, ctx.ICompareNotEqual(discarded, Const(0)));
            Operand outward = mode switch
            {
                RoundMode.Rm => ctx.ICompareNotEqual(sign, Const(0)),
                RoundMode.Rp => ctx.ICompareEqual(sign, Const(0)),
                _ => Const(0),
            };
            Operand increment = ctx.ConditionalSelect(ctx.BitwiseAnd(inexact, outward), Const(1), Const(0));
            Operand expBits = ctx.ShiftLeft(ctx.IMaximumS32(Const(0), ctx.IAdd(exponent, Const(127))), Const(23));
            Operand encoded = ctx.IAdd(ctx.BitwiseOr(expBits, ctx.BitwiseAnd(fraction, Const(FractionMask))), increment);
            Operand overflow = ctx.ConditionalSelect(outward, Const(Infinity), Const(Infinity - 1));
            encoded = ctx.ConditionalSelect(ctx.ICompareGreater(exponent, Const(127)), overflow, encoded);
            encoded = ctx.ConditionalSelect(IsZero(ctx, magnitude), Const(0), encoded);
            return ctx.ConditionalSelect(finite, ctx.BitwiseOr(encoded, sign), special);
        }
    }
}
