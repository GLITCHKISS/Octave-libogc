#include "Signals.h"
#include "Nodes/Node.h"

void Signal::Emit(const std::vector<Datum>& args)
{
    mEmitting = true;

    for (auto it = mConnectionMap.begin(); it != mConnectionMap.end();)
    {
        Node* node = it->first.Get<Node>();
        if (node == nullptr)
        {
            // The NodePtr is invalid (it was destroyed)
            it = mConnectionMap.erase(it);
        }
        else
        {
            if (it->second.mFuncPointer != nullptr)
            {
                SignalHandlerFP handler = it->second.mFuncPointer;
                handler(node, args);
            }

            it++;
        }
    }

    mEmitting = false;

    // Handle any pending connects/disconnects
    for (uint32_t i = 0; i < mPendingDisconnects.size(); ++i)
    {
        mConnectionMap.erase(mPendingDisconnects[i]);
    }
    for (uint32_t i = 0; i < mPendingConnects.size(); ++i)
    {
        mConnectionMap.insert({ mPendingConnects[i] });
    }
}

void Signal::Connect(Node* node, SignalHandlerFP func)
{
    if (node != nullptr)
    {
        CleanupDeadConnections();
        NodePtrWeak nodePtrWeak = ResolveWeakPtr(node);

        if (mEmitting)
        {
            SignalHandlerFunc handler;
            handler.mFuncPointer = func;
            mPendingConnects.push_back({ nodePtrWeak, handler });
        }
        else
        {
            mConnectionMap[nodePtrWeak].mFuncPointer = func;
        }
    }
}

void Signal::Disconnect(Node* node)
{
    if (node != nullptr)
    {
        NodePtrWeak nodePtrWeak = ResolveWeakPtr(node);

        if (mEmitting)
        {
            mPendingDisconnects.push_back(nodePtrWeak);
        }
        else
        {
            mConnectionMap.erase(nodePtrWeak);
        }
    }
}

void Signal::CleanupDeadConnections()
{
    if (mEmitting)
        return;

    for (auto it = mConnectionMap.begin(); it != mConnectionMap.end();)
    {
        Node* node = it->first.Get<Node>();
        if (node == nullptr)
        {
            // The NodePtr is invalid (it was destroyed)
            it = mConnectionMap.erase(it);
        }
        else
        {
            it++;
        }
    }
}
