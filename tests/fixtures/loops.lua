local function sumTo(n)
    local total = 0
    for i = 1, n do
        total = total + i
    end
    return total
end

return sumTo(10)
