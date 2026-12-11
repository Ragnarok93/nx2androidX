using Ryujinx.Graphics.Shader.IntermediateRepresentation;
using System;

namespace Ryujinx.Graphics.Shader.Translation.Optimizations
{
    static class BranchElimination
    {
        public static bool RunPass(BasicBlock block)
        {
            if (block.HasBranch && IsRedundantBranch(block, (Operation)block.GetLastOp(), Next(block)))
            {
                block.Branch = null;

                return true;
            }

            return false;
        }

        private static bool IsRedundantBranch(BasicBlock block, Operation current, BasicBlock nextBlock)
        {
            // Here we check that:
            // - The current block ends with a branch.
            // - The next block only contains a branch.
            // - The branch on the next block is unconditional.
            // - Both branches are jumping to the same location.
            // - Each phi at the target reads the same value from both paths.

            if (nextBlock?.Operations.First?.Value is not Operation next)
            {
                return false;
            }

            if (next.Inst != Instruction.Branch)
            {
                return false;
            }

            return current.Dest == next.Dest && HasEquivalentPhiInputs(block, nextBlock);
        }

        private static bool HasEquivalentPhiInputs(BasicBlock block, BasicBlock nextBlock)
        {
            // Copy propagation can leave the fallthrough block with only a branch
            // while its original values survive as phi inputs at the shared target.
            foreach (INode node in block.Branch.Operations)
            {
                if (node is not PhiNode phi)
                {
                    break;
                }

                Operand taken = null;
                Operand fallthrough = null;

                for (int index = 0; index < phi.SourcesCount; index++)
                {
                    BasicBlock predecessor = phi.GetBlock(index);
                    if (predecessor == block)
                    {
                        taken = phi.GetSource(index);
                    }
                    else if (predecessor == nextBlock)
                    {
                        fallthrough = phi.GetSource(index);
                    }
                }

                if (taken == null || fallthrough == null)
                {
                    return false;
                }

                if (taken != fallthrough &&
                    (taken.Type != OperandType.Constant || fallthrough.Type != OperandType.Constant ||
                     taken.Value != fallthrough.Value))
                {
                    return false;
                }
            }

            return true;
        }

        private static BasicBlock Next(BasicBlock block)
        {
            block = block.Next;

            while (block != null && block.Operations.Count == 0)
            {
                if (block.HasBranch)
                {
                    throw new InvalidOperationException("Found a bogus empty block that \"ends with a branch\".");
                }

                block = block.Next;
            }

            return block;
        }
    }
}
