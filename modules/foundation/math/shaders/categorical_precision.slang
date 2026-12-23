#pragma once
// The pinned Slang compiler emits the HLSL precise qualifier verbatim for Metal. Metal compute
// libraries already use safe math. Keep precise on the other targets to preserve ticket boundaries.
static float AccumulateCategoricalWeight(float total, float weight)
{
    __target_switch
    {
        case metal:
            return total + weight;
        default:
            precise float sum = total + weight;
            return sum;
    }
}

static float ScaleCategoricalTicketBound(float cumulative, float total, uint proportionalTickets)
{
    __target_switch
    {
        case metal:
            return (cumulative / total) * float(proportionalTickets);
        default:
            precise float scaled = (cumulative / total) * float(proportionalTickets);
            return scaled;
    }
}
