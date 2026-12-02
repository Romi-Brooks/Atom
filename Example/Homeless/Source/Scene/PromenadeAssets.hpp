#ifndef ATOM_HOMELESS_PROMENADEASSETS_HPP
#define ATOM_HOMELESS_PROMENADEASSETS_HPP

#include <memory>
#include <vector>

#include <Atom/Core/Concurrency/Job.hpp>

namespace homeless {

// Decodes the scene's CPU assets. Jobs own the results until they finish,
// including when the player closes the menu during loading.
class PromenadeAssets final {
    public:
        PromenadeAssets();
        [[nodiscard]] auto IsReady() const -> bool;

    private:
        friend class PromenadeScreen;
        struct Data;
        std::shared_ptr<Data> data_;
        std::vector<atom::job::JobHandle> jobs_;
};

} // namespace homeless

#endif // ATOM_HOMELESS_PROMENADEASSETS_HPP
